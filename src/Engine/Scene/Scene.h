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
	// 延迟挂接时重新查找父节点。父标识为零表示场景根，场景更换或父节点移除时拒绝。
	bool attachModel(const ModelAsset& asset, std::uint64_t sceneId, SceneNode::Id parentId = 0);
	// 主线程在版本发布后调用。仅替换能可靠匹配的网格和材质，返回更新的实例网格数。
	std::size_t refreshModel(const ModelAsset& asset);
	void createModel(const std::string& modelPath, AssetManager& assets);
	// 返回重新计算的世界矩阵数量，包含受影响的后代节点。
	std::size_t updateWorldTransforms();
	std::uint64_t getInstanceId() const { return instanceId_; }
	// 从屏幕像素生成拾取结果。第一版使用 Mesh 的世界空间 AABB，避免编辑器依赖 GPU ID Pass。
	SceneNode* pickObject(const Camera& camera, float mouseX, float mouseY,
		int viewportWidth, int viewportHeight, Mesh** pickedMesh = nullptr);
	SceneNode* pickObject(const CameraView& view, const glm::vec2& point,
		const glm::vec2& viewportSize, Mesh** pickedMesh = nullptr);
	// 成功时移交所有权。拒绝操作时，传入的 unique_ptr 仍持有原对象。
	// 父节点传 nullptr 表示挂到场景根节点。
	bool attach(std::unique_ptr<SceneNode>&& node, SceneNode* parent = nullptr);
	// 重新指定父节点时保留节点的局部变换。
	bool reparent(SceneNode* node, SceneNode* parent = nullptr);
	std::unique_ptr<SceneNode> detach(SceneNode* node);
	// 按标识在当前场景树中查找，返回的指针仅供借用。
	SceneNode* findNode(SceneNode::Id id) const;
	// 方向光的 param 是方向，点光和聚光灯的 param 是位置。
	Light* AddLight(LightType type, const glm::vec3& param,
		const glm::vec3& color, float intensity);

	const LightCollection& GetAllLights() const { return *lights_; }
	std::shared_ptr<const LightCollection> retainLights() const { return lights_; }
	const std::vector<std::unique_ptr<SceneNode>>& getRootChildren() const { return root_->getChildren(); }
	std::vector<SceneNode*> getMeshNodes() const;
	std::vector<SceneNode*> getVisibleMeshNodes() const;
	std::vector<SceneNode*> getVisibleRenderNodes() const;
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

	static std::unique_ptr<SceneNode> instantiateModelNode(const ModelNodeAsset& node, const ModelAsset& asset);
	std::size_t updateWorldTransform(SceneNode& node, const glm::mat4& parentWorld, bool parentChanged);
	static void collectRenderNodes(SceneNode* node, std::vector<SceneNode*>& objects, bool visibleOnly, bool includeFog);
	std::string environmentHdrPath_;
};

NAMESPACE_END
