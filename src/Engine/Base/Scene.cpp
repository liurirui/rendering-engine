#include "Scene.h"
#include "Camera.h"
#include "AssetManager.h"
#include "Model.h"
#include "Logger.h"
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
	: root_(new GameObject(sceneName)), instanceId_(nextSceneInstanceId()) {
	root_->sceneRoot_ = true;
}

// Scene 管理世界对象、灯光和资源引用；具体渲染 pass 由 Renderer 负责。
Scene::~Scene() {
	for (auto light : lights) {
		delete light;
	}
	delete root_;
}

void Scene::collectRenderableObjects(GameObject* node, std::vector<GameObject*>& objects) {
	if (!node->getMeshes().empty()) objects.push_back(node);
	for (auto* child : node->getChildren()) {
		collectRenderableObjects(child, objects);
	}
}

std::vector<GameObject*> Scene::GetRenderableObjects() const {
	std::vector<GameObject*> objects;
	collectRenderableObjects(root_, objects);
	return objects;
}

bool Scene::owns(const GameObject* node) const {
	for (auto* ancestor = node; ancestor; ancestor = ancestor->getParent()) {
		if (ancestor == root_) return true;
	}
	return false;
}

bool Scene::attach(GameObject* node, GameObject* parent) {
	if (!parent) parent = root_;
	if (!node || node->sceneRoot_ || node->getParent() || !owns(parent)) return false;
	parent->linkChild(node);
	return true;
}

bool Scene::reparent(GameObject* node, GameObject* parent) {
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

std::unique_ptr<GameObject> Scene::detach(GameObject* node) {
	if (!node || node == root_ || !owns(node)) return {};
	node->getParent()->unlinkChild(node);
	return std::unique_ptr<GameObject>(node);
}

// 通过 AssetManager 获取可共享资源，再实例化为场景 GameObject 树。
void Scene::createModel(const std::string& modelPath, AssetManager& assets) {
	auto modelAsset = assets.loadModelAsset(modelPath);
	if (!modelAsset) {
		Logger::Error("Scene createModel failed: model asset is null. path=" + modelPath);
		return;
	}

	std::unique_ptr<GameObject> modelGo(Model::instantiate(modelAsset));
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

GameObject* Scene::pickObject(const Camera& camera, float mouseX, float mouseY,
    int viewportWidth, int viewportHeight, Mesh** pickedMesh) {
    if (viewportWidth <= 0 || viewportHeight <= 0) {
        if (pickedMesh) *pickedMesh = nullptr;
        return nullptr;
    }
    const glm::vec2 viewportSize(viewportWidth, viewportHeight);
    return pickObject(camera.getView(viewportSize.x / viewportSize.y),
        glm::vec2(mouseX, mouseY), viewportSize, pickedMesh);
}

GameObject* Scene::pickObject(const CameraView& view, const glm::vec2& point,
    const glm::vec2& viewportSize, Mesh** pickedMesh) {
    if (pickedMesh) {
        *pickedMesh = nullptr;
    }

    glm::vec3 rayOrigin;
    glm::vec3 rayDirection;
    if (!view.screenRay(point, viewportSize, rayOrigin, rayDirection)) return nullptr;
    float closestDistance = (std::numeric_limits<float>::max)();
    GameObject* closestObject = nullptr;
    Mesh* closestMesh = nullptr;

    updateWorldTransforms();
    for (GameObject* object : GetRenderableObjects()) {
        if (!object || !object->IsActiveSelf() || !object->GetTransform()) {
            continue;
        }
        for (Mesh* mesh : object->getMeshes()) {
            if (!mesh || !mesh->localBounds.isValid()) {
                continue;
            }
            const Bounds worldBounds = mesh->localBounds.transformed(object->GetTransform()->worldMaterix);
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
void Scene::updateWorldTransform(GameObject* go) {
	if (!go->GetTransform()) return;
	glm::mat4 parentWorldMaterix = glm::mat4(1.0);
	if (go->getParent()) parentWorldMaterix = go->getParent()->GetTransform()->worldMaterix;
	go->GetTransform()->worldMaterix = parentWorldMaterix * go->GetTransform()->getLocalMatrix();
	for (auto children : go->getChildren()) {
		updateWorldTransform(children);
	}
}

NAMESPACE_END
