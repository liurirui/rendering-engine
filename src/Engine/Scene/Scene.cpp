#include "Scene.h"
#include <Base/Camera.h>
#include <Assets/AssetManager.h>
#include <Assets/AssetTypes.h>
#include <Base/Logger.h>
#include <algorithm>
#include <atomic>
#include <limits>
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

} // namespace

namespace {
std::uint64_t nextSceneInstanceId() {
	static std::atomic<std::uint64_t> next{1};
	return next.fetch_add(1, std::memory_order_relaxed);
}
}

Scene::Scene(const std::string& sceneName)
	: root_(new SceneNode(sceneName)), instanceId_(nextSceneInstanceId()) {
	root_->sceneRoot_ = true;
}

// Scene 管理世界对象、灯光和资源引用；具体渲染 pass 由 Renderer 负责。
Scene::~Scene() {
	for (auto light : lights) {
		delete light;
	}
	delete root_;
}

void Scene::collectMeshNodes(SceneNode* node, std::vector<SceneNode*>& objects, bool visibleOnly) {
	if (visibleOnly && !node->isVisibleSelf()) return;
	if (!node->getMeshes().empty()) objects.push_back(node);
	for (auto* child : node->getChildren()) {
		collectMeshNodes(child, objects, visibleOnly);
	}
}

std::vector<SceneNode*> Scene::getMeshNodes() const {
	std::vector<SceneNode*> objects;
	collectMeshNodes(root_, objects, false);
	return objects;
}

std::vector<SceneNode*> Scene::getVisibleMeshNodes() const {
	std::vector<SceneNode*> objects;
	collectMeshNodes(root_, objects, true);
	return objects;
}

bool Scene::isVisibleInHierarchy(const SceneNode* node) const {
	for (auto* ancestor = node; ancestor; ancestor = ancestor->getParent()) {
		if (!ancestor->isVisibleSelf()) return false;
		if (ancestor == root_) return true;
	}
	return false;
}

bool Scene::owns(const SceneNode* node) const {
	for (auto* ancestor = node; ancestor; ancestor = ancestor->getParent()) {
		if (ancestor == root_) return true;
	}
	return false;
}

bool Scene::attach(SceneNode* node, SceneNode* parent) {
	if (!parent) parent = root_;
	if (!node || node->sceneRoot_ || node->getParent() || !owns(parent)) return false;
	parent->linkChild(node);
	return true;
}

bool Scene::reparent(SceneNode* node, SceneNode* parent) {
	if (!parent) parent = root_;
	if (!node || node == root_ || !owns(node) || !owns(parent)) return false;

	for (auto* ancestor = parent; ancestor; ancestor = ancestor->getParent()) {
		if (ancestor == node) return false;
	}
	auto* previousParent = node->getParent();
	if (previousParent != parent) {
		// Allocate before unlinking so the original tree survives an allocation failure.
		parent->children_.push_back(node);
		previousParent->unlinkChild(node);
		node->parent_ = parent;
	}
	return true;
}

std::unique_ptr<SceneNode> Scene::detach(SceneNode* node) {
	if (!node || node == root_ || !owns(node)) return {};
	node->getParent()->unlinkChild(node);
	return std::unique_ptr<SceneNode>(node);
}

std::unique_ptr<SceneNode> Scene::instantiateModel(const ModelAsset& asset) {
    return asset.root ? instantiateModelNode(*asset.root, asset) : nullptr;
}

std::unique_ptr<SceneNode> Scene::instantiateModelNode(const ModelNodeAsset& node, const ModelAsset& asset) {
    // 实例化只创建场景树和实例状态；MeshAsset 的 GPU resource 通过 shared_ptr 复用。
    std::unique_ptr<SceneNode> go(new SceneNode(node.name));
    go->getTransform().SetSourceLocalMatrix(node.localTransform);

    for (size_t meshIndex : node.meshIndices) {
        if (meshIndex >= asset.meshes.size() || !asset.meshes[meshIndex]) {
            continue;
        }
        const std::shared_ptr<MeshAsset>& meshAsset = asset.meshes[meshIndex];
        std::unique_ptr<Mesh> mesh(new Mesh());
        mesh->name = meshAsset->name;
        // 实例只保存轻量 Bounds、材质与共享 GPU resource；正常路径不再复制整份 CPU 几何。
        mesh->localBounds = meshAsset->localBounds;
        mesh->hasNormals = meshAsset->hasNormals;
        mesh->hasTexCoords = meshAsset->hasTexCoords;
        mesh->hasTangents = meshAsset->hasTangents;
        mesh->materialAsset = meshAsset->material;
        mesh->resource = meshAsset->resource;
        if (!mesh->resource) {
            Logger::Error("Skipping mesh without a shared resource. mesh=" + meshAsset->name);
            continue;
        }
        go->addMesh(std::move(mesh));
    }

    for (const auto& child : node.children) {
        if (!child) continue;
        auto childGo = instantiateModelNode(*child, asset);
        go->linkChild(childGo.get());
        childGo.release();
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
	if (!attach(modelGo.get())) {
		Logger::Error("Scene createModel failed: could not attach model. path=" + modelPath);
		return;
	}
	modelGo.release();
	modelAssets.emplace_back(modelAsset);
	Logger::Info("Scene model created. path=" + modelPath);
}


DirectionLight* Scene::GetMainDirectionalLight() const {
	return mainDirectionalLight;
}

Light* Scene::AddLight(LightType type, const glm::vec3& param, const glm::vec3& color, float intensity) {
	Light* newLight = nullptr;

	switch (type) {
		case LightType::Direction: {
			DirectionLight* dirLight = new DirectionLight(param, color, intensity);
			newLight = dirLight;

			if (!mainDirectionalLight) {
				mainDirectionalLight = static_cast<DirectionLight*>(newLight);
			}
			break;
		}
		case LightType::Point: {
			PointLight* pointLight = new PointLight(param, color, intensity);
			newLight = pointLight;
			break;
		}
		case LightType::Spot: {
			// 待添加
			break;
		}
	}
	if (newLight) {
		lights.push_back(newLight);
	}
	return newLight;
}

void Scene::updateWorldTransforms() {
	updateWorldTransform(root_);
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
        for (Mesh* mesh : object->getMeshes()) {
            if (!mesh || !mesh->localBounds.isValid()) {
                continue;
            }
            const Bounds worldBounds = mesh->localBounds.transformed(object->getTransform().worldMatrix);
            float distance = 0.0f;
            if (intersectRayBounds(rayOrigin, rayDirection, worldBounds, distance) &&
                distance < closestDistance) {
                closestDistance = distance;
                closestObject = object;
                closestMesh = mesh;
            }
        }
    }

    if (pickedMesh) {
        *pickedMesh = closestMesh;
    }
    return closestObject;
}

// 父节点矩阵递归向下传播，Transform 内部再组合运行时 TRS 与导入矩阵。
void Scene::updateWorldTransform(SceneNode* go) {
	glm::mat4 parentWorldMatrix = glm::mat4(1.0);
	if (go->getParent()) parentWorldMatrix = go->getParent()->getTransform().worldMatrix;
	go->getTransform().worldMatrix = parentWorldMatrix * go->getTransform().getLocalMatrix();
	for (auto children : go->getChildren()) {
		updateWorldTransform(children);
	}
}

NAMESPACE_END
