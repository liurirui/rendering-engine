#include "Scene.h"
#include <Base/Camera.h>
#include <Assets/AssetManager.h>
#include <Assets/AssetTypes.h>
#include <Base/Logger.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <tuple>
#include <utility>
NAMESPACE_START

namespace {
std::uint64_t nextSceneInstanceId() {
	static std::atomic<std::uint64_t> next{1};
	return next.fetch_add(1, std::memory_order_relaxed);
}

template<class Visitor>
void visitSubtree(SceneNode& node, const Visitor& visit) {
	visit(node);
	for (const auto& child : node.getChildren()) {
		visitSubtree(*child, visit);
	}
}
}

Scene::Scene(const std::string& sceneName)
	: root_(std::make_unique<SceneNode>(sceneName)), instanceId_(nextSceneInstanceId()) {
	root_->sceneRoot_ = true;
	nodesById_.emplace(root_->getId(), root_.get());
}

void Scene::collectRenderNodes(SceneNode* node, std::vector<SceneNode*>& objects, bool visibleOnly, bool includeFog) {
	if (visibleOnly && !node->isVisibleSelf()) return;
	if (!node->getMeshes().empty() || (includeFog && node->getFogMedium())) objects.push_back(node);
	for (const auto& child : node->getChildren()) {
		collectRenderNodes(child.get(), objects, visibleOnly, includeFog);
	}
}

std::vector<SceneNode*> Scene::getMeshNodes() const {
	std::vector<SceneNode*> objects;
	collectRenderNodes(root_.get(), objects, false, false);
	return objects;
}

std::vector<SceneNode*> Scene::getVisibleMeshNodes() const {
	std::vector<SceneNode*> objects;
	collectRenderNodes(root_.get(), objects, true, false);
	return objects;
}

std::vector<SceneNode*> Scene::getVisibleRenderNodes() const {
	std::vector<SceneNode*> objects;
	collectRenderNodes(root_.get(), objects, true, true);
	return objects;
}

bool Scene::isVisibleInHierarchy(const SceneNode* node) const {
	for (auto* ancestor = node; ancestor; ancestor = ancestor->getParent()) {
		if (!ancestor->isVisibleSelf()) return false;
		if (ancestor == root_.get()) return true;
	}
	return false;
}

bool Scene::owns(const SceneNode* node) const {
	return node && findNode(node->getId()) == node;
}

bool Scene::attach(std::unique_ptr<SceneNode>&& node, SceneNode* parent) {
	if (!parent) parent = root_.get();
	if (!node || node->sceneRoot_ || node->getParent() || !owns(parent)) return false;
	auto& subtree = *node;
	try {
		visitSubtree(subtree, [this](SceneNode& entry) { nodesById_.emplace(entry.getId(), &entry); });
		parent->linkChild(std::move(node));
	} catch (...) {
		// 向索引或父节点的子节点数组分配空间时都可能失败，此时所有权仍在调用方。
		unindexSubtree(subtree);
		throw;
	}
	subtree.transform_.dirty_ = true;
	return true;
}

bool Scene::reparent(SceneNode* node, SceneNode* parent) {
	if (!parent) parent = root_.get();
	if (!node || node == root_.get() || !owns(node) || !owns(parent)) return false;

	for (auto* ancestor = parent; ancestor; ancestor = ancestor->getParent()) {
		if (ancestor == node) return false;
	}
	auto* previousParent = node->getParent();
	if (previousParent != parent) {
		// 先分配空间再解除原父子关系，分配失败时原场景树仍然完整。
		auto& destination = parent->children_.emplace_back();
		destination = previousParent->unlinkChild(node);
		node->parent_ = parent;
		node->transform_.dirty_ = true;
	}
	return true;
}

std::unique_ptr<SceneNode> Scene::detach(SceneNode* node) {
	if (!node || node == root_.get() || !owns(node)) return {};
	auto detached = node->getParent()->unlinkChild(node);
	unindexSubtree(*detached);
	return detached;
}

void Scene::unindexSubtree(SceneNode& node) {
	visitSubtree(node, [this](SceneNode& entry) { nodesById_.erase(entry.getId()); });
}

SceneNode* Scene::findNode(SceneNode::Id id) const {
	const auto found = nodesById_.find(id);
	return found == nodesById_.end() ? nullptr : found->second;
}

std::unique_ptr<SceneNode> Scene::instantiateModel(const ModelAsset& asset) {
    return asset.root ? instantiateModelNode(*asset.root, asset) : nullptr;
}

static void assignMeshAsset(Mesh& mesh, const ModelAsset& model, const std::shared_ptr<MeshAsset>& meshAsset) {
    mesh.sourceModel = model.weak_from_this().lock();
    mesh.source = meshAsset;
    mesh.localBounds = meshAsset->localBounds;
    mesh.hasNormals = meshAsset->hasNormals;
    mesh.hasTexCoords = meshAsset->hasTexCoords;
    mesh.hasTangents = meshAsset->hasTangents;
    mesh.materialAsset = meshAsset->material;
    mesh.resource = meshAsset->resource;
    if (mesh.materialInstance) mesh.materialInstance->baseMaterial = mesh.materialAsset;
}

bool Scene::attachModel(const ModelAsset& asset, std::uint64_t sceneId, SceneNode::Id parentId) {
    if (sceneId != instanceId_) return false;
    auto* parent = parentId ? findNode(parentId) : nullptr;
    if (parentId && !parent) return false;
    return attach(instantiateModel(asset), parent);
}

std::size_t Scene::refreshModel(const ModelAsset& asset) {
    std::unordered_map<std::string, std::shared_ptr<MeshAsset>> replacements;
    for (const auto& mesh : asset.meshes)
        if (mesh && mesh->resource && !mesh->meshKey.empty()) replacements.emplace(mesh->meshKey, mesh);

    // 先收集再应用，保持节点、槽位、变换以及各实例的显式材质覆盖不变。
    struct Change { Mesh* mesh; std::shared_ptr<MeshAsset> source; };
    std::vector<Change> changes;
    for (auto* node : getMeshNodes()) {
        for (const auto& mesh : node->getMeshes()) {
            if (!mesh->source || mesh->source->meshKey.empty()) continue;
            const auto next = replacements.find(mesh->source->meshKey);
            if (next == replacements.end() || next->second == mesh->source) continue;
            if (mesh->source->materialKey.empty() || mesh->source->materialKey != next->second->materialKey) {
                Logger::Warn("Retaining mesh with unmatched material. mesh=" + mesh->name);
                continue;
            }
            // 手工指定的索引段没有跨版本身份。即使仍在界内，重导后也可能指向另一组面。
            if (mesh->range) {
                Logger::Warn("Retaining mesh with untracked index range. node=" + node->GetName() +
                    ", slot=" + std::to_string(mesh->slotId()) + ", mesh=" + mesh->name);
                continue;
            }
            changes.push_back({mesh.get(), next->second});
        }
    }
    for (const auto& change : changes) {
        assignMeshAsset(*change.mesh, asset, change.source);
    }
    return changes.size();
}

std::unique_ptr<SceneNode> Scene::instantiateModelNode(const ModelNodeAsset& node, const ModelAsset& asset) {
    // 实例化只创建场景树和实例状态。不同实例通过 shared_ptr 共享 MeshAsset 的 GPU 资源。
    auto go = std::make_unique<SceneNode>(node.name);
    go->getTransform().SetSourceLocalMatrix(node.localTransform);

    for (size_t meshIndex : node.meshIndices) {
        if (meshIndex >= asset.meshes.size() || !asset.meshes[meshIndex]) {
            continue;
        }
        const std::shared_ptr<MeshAsset>& meshAsset = asset.meshes[meshIndex];
        auto mesh = std::make_unique<Mesh>();
        mesh->name = meshAsset->name;
        assignMeshAsset(*mesh, asset, meshAsset);
        if (!mesh->resource) {
            Logger::Error("Skipping mesh without a shared resource. mesh=" + meshAsset->name);
            continue;
        }
        go->addMesh(std::move(mesh));
    }

    for (const auto& child : node.children) {
        if (!child) continue;
        go->linkChild(instantiateModelNode(*child, asset));
    }

    return go;
}

// 通过 AssetManager 获取可共享资源，再实例化为场景 SceneNode 树。
void Scene::createModel(const std::string& modelPath, AssetManager& assets) {
	auto modelAsset = assets.loadModelAsset(modelPath);
	if (!modelAsset) {
		Logger::Error("Scene createModel failed: model asset is null. path=" + modelPath);
		return;
	}

	auto modelGo = instantiateModel(*modelAsset);
	if (!attach(std::move(modelGo))) {
		Logger::Error("Scene createModel failed: could not attach model. path=" + modelPath);
		return;
	}
	Logger::Info("Scene model created. path=" + modelPath);
}


DirectionLight* Scene::GetMainDirectionalLight() const {
	return mainDirectionalLight;
}

Light* Scene::AddLight(LightType type, const glm::vec3& param, const glm::vec3& color, float intensity) {
	std::unique_ptr<Light> newLight;

	switch (type) {
		case LightType::Direction: {
			newLight = std::make_unique<DirectionLight>(param, color, intensity);
			break;
		}
		case LightType::Point: {
			newLight = std::make_unique<PointLight>(param, color, intensity);
			break;
		}
		case LightType::Spot: {
			newLight = std::make_unique<SpotLight>(param, glm::vec3(0, -1, 0), color, intensity);
			break;
		}
	}
	auto* light = newLight.get();
	if (light) {
		lights_->push_back(std::move(newLight));
		if (!mainDirectionalLight && type == LightType::Direction) {
			mainDirectionalLight = static_cast<DirectionLight*>(light);
		}
	}
	return light;
}

std::size_t Scene::updateWorldTransforms() {
	return updateWorldTransform(*root_, glm::mat4(1.f), false);
}

SceneNode* Scene::pickObject(const Camera& camera, float mouseX, float mouseY,
    int viewportWidth, int viewportHeight, Mesh** pickedMesh) {
    if (viewportWidth <= 0 || viewportHeight <= 0) {
        if (pickedMesh) *pickedMesh = nullptr;
        return nullptr;
    }
    const glm::vec2 viewportSize(viewportWidth, viewportHeight);
    return pickObject(camera.getView(viewportSize.x / viewportSize.y),
        glm::vec2(mouseX, mouseY), viewportSize, pickedMesh);
}

SceneNode* Scene::pickObject(const CameraView& view, const glm::vec2& point,
    const glm::vec2& viewportSize, Mesh** pickedMesh) {
    const auto hit = pickFace(view, point, viewportSize);
    auto* object = hit ? findNode(hit->node) : nullptr;
    if (pickedMesh) *pickedMesh = object ? object->findMesh(hit->slot) : nullptr;
    return object;
}

std::optional<MeshHit> Scene::pickFace(const CameraView& view, const glm::vec2& point, const glm::vec2& viewportSize) {
    if (!(point.x >= 0 && point.y >= 0 && point.x < viewportSize.x && point.y < viewportSize.y))
        return std::nullopt;
    glm::vec3 origin, direction;
    if (!view.screenRay(point, viewportSize, origin, direction)) return std::nullopt;
    auto hit = pickRay(origin, direction);
    if (!hit) return std::nullopt;
    // 屏幕选择止于实际投影的远裁剪面。不能用固定相机距离截断斜向射线。
    const auto clip = glm::dmat4(view.viewProjection()) * glm::dvec4(hit->position, 1);
    if (!(clip.w > 0 && clip.z <= clip.w)) return std::nullopt;
    return hit;
}

std::optional<MeshHit> Scene::pickRay(const glm::dvec3& origin, const glm::dvec3& direction) {
    if (glm::any(glm::isnan(origin)) || glm::any(glm::isinf(origin)) ||
        glm::any(glm::isnan(direction)) || glm::any(glm::isinf(direction))) return std::nullopt;
    const auto components = glm::abs(direction);
    const double scale = (std::max)({components.x, components.y, components.z});
    if (scale == 0) return std::nullopt;

    std::optional<MeshHit> best;
    updateWorldTransforms();
    for (const auto* node : getVisibleMeshNodes()) {
        const glm::dmat4 world(node->getTransform().worldMatrix());
        const auto determinant = glm::determinant(world);
        if (!std::isfinite(determinant) || determinant == 0) continue;
        const auto inverse = glm::inverse(world);
        // 平移只作用于原点。保留逆变换后的方向长度，跨对象时统一使用世界命中距离。
        const glm::dvec3 localOrigin(inverse * glm::dvec4(origin, 1));
        const glm::dvec3 localDirection(inverse * glm::dvec4(direction / scale, 0));
        for (const auto& mesh : node->getMeshes()) {
            const auto& asset = mesh->source;
            if (!mesh->visible || !asset || !asset->bvh ||
                !intersectsBounds(mesh->localBounds, localOrigin, localDirection)) continue;
            const auto range = mesh->range.value_or(MeshRange{0, static_cast<std::uint32_t>(asset->indices.size())});
            const auto hit = asset->bvh->intersect(*asset, range, localOrigin, localDirection);
            if (!hit) continue;
            const glm::dvec3 point(world * glm::dvec4(hit->position, 1));
            const auto offset = point - origin;
            const double distance = std::hypot(offset.x, offset.y, offset.z);
            if (!std::isfinite(distance)) continue;
            MeshHit candidate{node->getId(), mesh->slotId(), hit->face, point, hit->barycentric, distance};
            // 同距命中不依赖遍历顺序，重排槽位仍选中同一个面。
            if (best) {
                if (sameHitDistance(distance, best->distance)) {
                    if (std::tie(candidate.node, candidate.slot, candidate.face) >=
                        std::tie(best->node, best->slot, best->face)) continue;
                } else if (distance > best->distance) continue;
            }
            best = candidate;
        }
    }
    return best;
}

// 父节点矩阵递归向下传播，Transform 内部再组合运行时 TRS 与导入矩阵。
std::size_t Scene::updateWorldTransform(SceneNode& node, const glm::mat4& parentWorld, bool parentChanged) {
	auto& transform = node.transform_;
	const bool changed = parentChanged || transform.dirty_;
	if (changed) {
		transform.world_ = parentWorld * transform.getLocalMatrix();
		transform.dirty_ = false;
	}
	std::size_t updated = changed ? 1 : 0;
	for (const auto& child : node.getChildren())
		updated += updateWorldTransform(*child, transform.world_, changed);
	return updated;
}

NAMESPACE_END
