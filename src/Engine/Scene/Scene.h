#pragma once
#include "SceneNode.h"
#include <Base/Light.h>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

NAMESPACE_START
class AssetManager;
class Camera;
struct CameraView;
struct ModelAsset;
struct ModelNodeAsset;

// Scene 描述“世界中有什么”，不负责选择 Shader 或绑定材质。
class Scene {
public:
	explicit Scene(const std::string& sceneName);
	Scene(const Scene&) = delete;
	Scene& operator=(const Scene&) = delete;

	void setEnvironmentHdrPath(const std::string& path) { environmentHdrPath_ = path; }
	const std::string& getEnvironmentHdrPath() const { return environmentHdrPath_; }
	static std::unique_ptr<SceneNode> instantiateModel(const ModelAsset& asset);
	void createModel(const std::string& modelPath, AssetManager& assets);
	// Returns the number of world matrices recomputed, including affected descendants.
	std::size_t updateWorldTransforms();
	std::uint64_t getInstanceId() const { return instanceId_; }
	// 从屏幕像素生成拾取结果。第一版使用 Mesh 的世界空间 AABB，避免编辑器依赖 GPU ID Pass。
	SceneNode* pickObject(const Camera& camera, float mouseX, float mouseY,
		int viewportWidth, int viewportHeight, Mesh** pickedMesh = nullptr);
	SceneNode* pickObject(const CameraView& view, const glm::vec2& point,
		const glm::vec2& viewportSize, Mesh** pickedMesh = nullptr);
	// Ownership transfers on success. On rejection, the passed unique_ptr is left unchanged.
	// Pass nullptr as the parent to attach to the scene root.
	bool attach(std::unique_ptr<SceneNode>&& node, SceneNode* parent = nullptr);
	// Keep the local transform when moving a node to a new parent.
	bool reparent(SceneNode* node, SceneNode* parent = nullptr);
	std::unique_ptr<SceneNode> detach(SceneNode* node);
	// Resolve an ID in the current scene tree. The returned pointer is borrowed.
	SceneNode* findNode(SceneNode::Id id) const;
	Light* AddLight(LightType type, const glm::vec3& param,
		const glm::vec3& color, float intensity);

	const LightCollection& GetAllLights() const { return *lights_; }
	std::shared_ptr<const LightCollection> retainLights() const { return lights_; }
	const std::vector<std::unique_ptr<SceneNode>>& getRootChildren() const { return root_->getChildren(); }
	std::vector<SceneNode*> getMeshNodes() const;
	std::vector<SceneNode*> getVisibleMeshNodes() const;
	bool isVisibleInHierarchy(const SceneNode* node) const;
	DirectionLight* GetMainDirectionalLight() const;

private:
	std::unique_ptr<SceneNode> root_;
	const std::uint64_t instanceId_;
	std::unordered_map<SceneNode::Id, SceneNode*> nodesById_;
	void unindexSubtree(SceneNode& node);
	bool owns(const SceneNode* node) const;
	std::shared_ptr<LightCollection> lights_ = std::make_shared<LightCollection>();
	DirectionLight* mainDirectionalLight = nullptr;
	// 保持已实例化模型的共享资产生命周期。
	std::vector<std::shared_ptr<ModelAsset>> modelAssets;

	static std::unique_ptr<SceneNode> instantiateModelNode(const ModelNodeAsset& node, const ModelAsset& asset);
	std::size_t updateWorldTransform(SceneNode& node, const glm::mat4& parentWorld, bool parentChanged);
	static void collectMeshNodes(SceneNode* node, std::vector<SceneNode*>& objects, bool visibleOnly);
	std::string environmentHdrPath_;
};

NAMESPACE_END
