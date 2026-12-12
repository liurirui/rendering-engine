#include "Scene.h"
#include <Base/Camera.h>
#include <Assets/AssetManager.h>
#include <Assets/AssetTypes.h>
#include <Base/Logger.h>
#include <algorithm>
#include <atomic>
#include <limits>
#include <utility>
NAMESPACE_START

namespace {

bool intersectRayBounds(const glm::vec3& origin, const glm::vec3& direction,
    const Bounds& bounds, float& distance) {
    if (!bounds.isValid()) {
        return false;
    }

    float nearDistance = 0.0f;
    float farDistance = (std::numeric_limits<float>::max)();
    for (int axis = 0; axis < 3; ++axis) {
        const float originAxis = origin[axis];
        const float directionAxis = direction[axis];
        if (glm::abs(directionAxis) < 1e-6f) {
            if (originAxis < bounds.min[axis] || originAxis > bounds.max[axis]) {
                return false;
            }
            continue;
        }

        float t0 = (bounds.min[axis] - originAxis) / directionAxis;
        float t1 = (bounds.max[axis] - originAxis) / directionAxis;
        if (t0 > t1) std::swap(t0, t1);
        nearDistance = (glm::max)(nearDistance, t0);
        farDistance = (glm::min)(farDistance, t1);
        if (nearDistance > farDistance) {
            return false;
        }
    }

    distance = nearDistance;
    return farDistance >= 0.0f;
}

} // 匿名命名空间结束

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
    if (pickedMesh) {
        *pickedMesh = nullptr;
    }

    glm::vec3 rayOrigin;
    glm::vec3 rayDirection;
    if (!view.screenRay(point, viewportSize, rayOrigin, rayDirection)) return nullptr;
    float closestDistance = (std::numeric_limits<float>::max)();
    SceneNode* closestObject = nullptr;
    Mesh* closestMesh = nullptr;

    updateWorldTransforms();
    for (SceneNode* object : getVisibleMeshNodes()) {
        for (const auto& mesh : object->getMeshes()) {
            if (!mesh || !mesh->visible || !mesh->localBounds.isValid() ||
                (mesh->range && (!mesh->resource || !mesh->range->valid(mesh->resource->indexCount()) ||
                    !mesh->range->indexCount))) {
                continue;
            }
            const Bounds worldBounds = mesh->localBounds.transformed(object->getTransform().worldMatrix());
            float distance = 0.0f;
            if (intersectRayBounds(rayOrigin, rayDirection, worldBounds, distance) &&
                distance < closestDistance) {
                closestDistance = distance;
                closestObject = object;
                closestMesh = mesh.get();
            }
        }
    }

    if (pickedMesh) {
        *pickedMesh = closestMesh;
    }
    return closestObject;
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
