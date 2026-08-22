#include"Scene.h"
#include<iostream>
#include <algorithm>
#include "AssetManager.h"
#include "Model.h"
#include "Base/Shader.h"
#include "Logger.h"
#include <limits>
#include <algorithm>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/matrix_inverse.hpp>
NAMESPACE_START

namespace {

bool intersectRayBounds(const glm::vec3& origin, const glm::vec3& direction,
    const Bounds& bounds, float& distance) {
    if (!bounds.isValid()) {
        return false;
    }

    float nearDistance = 0.0f;
    float farDistance = std::numeric_limits<float>::max();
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
        nearDistance = glm::max(nearDistance, t0);
        farDistance = glm::min(farDistance, t1);
        if (nearDistance > farDistance) {
            return false;
        }
    }

    distance = nearDistance;
    return farDistance >= 0.0f;
}

} // namespace

// Scene 管理世界对象、灯光和资源引用；具体渲染 pass 由 Renderer 负责。
Scene::~Scene() {
	for (auto light : lights) {
		delete light;
	}
	lights.clear();
	mainDirectionalLight = nullptr;

	modelAssets.clear();

	delete root;
	root = nullptr;
	renderableObjects.clear();
}
void Scene::addRenderable(Renderable* newRenderable) {
	
}

float Scene::calculateDistance(glm::vec3 cameraPosition,glm::vec3 meshPosition) {
	return glm::length(cameraPosition - meshPosition);
}

// sort translucent meshes by their distance to the camera (far to near)
void Scene::sortTranslucentMeshes(glm::vec3 cameraPosition) {
	
}

void Scene::storeObjectMeshes(GameObject* go) {
	// 预先收集包含 Mesh 的节点，Renderer 每帧无需重复遍历完整场景树。
	if (!go->meshes.empty()) renderableObjects.emplace_back(go);
	for (auto children : go->child) {
		storeObjectMeshes(children);
	}
}

// 通过 AssetManager 获取可共享资源，再实例化为场景 GameObject 树。
void Scene::createModel(const std::string& modelPath){
	std::shared_ptr<ModelAsset> modelAsset = assetManager
		? assetManager->loadModelAsset(modelPath)
		: Model::loadAsset(modelPath, nullptr);
	if (!modelAsset) {
		Logger::Error("Scene createModel failed: model asset is null. path=" + modelPath);
		return;
	}

	GameObject* modelGo = Model::instantiate(modelAsset);
	if (!modelGo) {
		Logger::Error("Scene createModel failed: instantiate returned null. path=" + modelPath);
		return;
	}

	modelAssets.emplace_back(modelAsset);
	addRootChild(modelGo);
	storeObjectMeshes(modelGo);
	Logger::Info("Scene model created. path=" + modelPath);
}


void Scene::updateMeshTransform() {
	
}

DirectionLight* Scene::GetMainDirectionalLight()const {
	if (mainDirectionalLight != nullptr) return mainDirectionalLight;
	else return nullptr;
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

void Scene::Start() {
	
}

void Scene::Update() {
	UpdateTransform(root);
	//updateMeshTransform();
}

GameObject* Scene::pickObject(const Camera& camera, float mouseX, float mouseY,
    int viewportWidth, int viewportHeight, Mesh** pickedMesh) const {
    if (pickedMesh) {
        *pickedMesh = nullptr;
    }
    if (viewportWidth <= 0 || viewportHeight <= 0) {
        return nullptr;
    }

    const float ndcX = (2.0f * mouseX) / static_cast<float>(viewportWidth) - 1.0f;
    const float ndcY = 1.0f - (2.0f * mouseY) / static_cast<float>(viewportHeight);
    const glm::mat4 projection = glm::perspective(glm::radians(camera.Zoom),
        static_cast<float>(viewportWidth) / static_cast<float>(viewportHeight), 0.1f, 1000.0f);
    const glm::mat4 inverseViewProjection = glm::inverse(projection * camera.GetViewMatrix());
    const glm::vec4 nearPoint = inverseViewProjection * glm::vec4(ndcX, ndcY, -1.0f, 1.0f);
    const glm::vec4 farPoint = inverseViewProjection * glm::vec4(ndcX, ndcY, 1.0f, 1.0f);
    if (glm::abs(nearPoint.w) < 1e-6f || glm::abs(farPoint.w) < 1e-6f) {
        return nullptr;
    }

    const glm::vec3 rayOrigin = glm::vec3(nearPoint) / nearPoint.w;
    const glm::vec3 rayEnd = glm::vec3(farPoint) / farPoint.w;
    const glm::vec3 rayDirection = glm::normalize(rayEnd - rayOrigin);
    float closestDistance = std::numeric_limits<float>::max();
    GameObject* closestObject = nullptr;
    Mesh* closestMesh = nullptr;

    for (GameObject* object : renderableObjects) {
        if (!object || !object->IsActiveSelf() || !object->GetTransform()) {
            continue;
        }
        for (Mesh* mesh : object->meshes) {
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
void Scene::UpdateTransform(GameObject* go) {
	if (!go->GetTransform()) return;
	glm::mat4 parentWorldMaterix = glm::mat4(1.0);
	if (go->parent) parentWorldMaterix = go->parent->GetTransform()->worldMaterix;
	go->GetTransform()->worldMaterix = parentWorldMaterix * go->GetTransform()->getLocalMatrix();
	for (auto children : go->child) {
		UpdateTransform(children);
	}
	//updateMeshTransform();
}

void Scene::DrawObjects(Shader& shader) {
	// 该接口主要供 depth/shadow pass 使用，只设置 model matrix，不绑定材质。
	shader.use();
	for (auto go : renderableObjects) {
		for (auto mesh : go->meshes) {
			shader.setMat4("model", go->GetTransform()->worldMaterix);
			mesh->draw();
		}
	}
}

void Scene::Render(Camera* camera, RenderGraph& rg) {

	
}

NAMESPACE_END
