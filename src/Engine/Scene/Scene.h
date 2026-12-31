#pragma once
#include "SceneNode.h"
#include "ModelPlayback.h"
#include "MeshPose.h"
#include <Base/Light.h>
#include <Base/Billboard.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

NAMESPACE_START
class AssetManager;
class Camera;
struct CameraView;
struct ModelAsset;
struct ModelNodeAsset;
struct RenderFrameInput;
struct SceneMotion;

// 节点与槽号在当前场景内解析。face 是该版完整索引缓冲中的三角形序号。
// position 和 distance 使用世界单位，barycentric 按索引顺序保存三个顶点权重。
struct MeshHit {
    SceneNode::Id node;
    Mesh::SlotId slot;
    std::uint32_t face;
    glm::dvec3 position;
    glm::dvec3 barycentric;
    double distance;
    // 形变网格的视口命中仅提供当前包围盒入口，face 与 barycentric 此时无效。
    bool hasFace = true;
};

struct ModelMeshAttachment {
    std::size_t node;
    std::size_t attachment;
};

// Scene 描述“世界中有什么”，不负责选择 Shader 或绑定材质。
class Scene {
public:
	explicit Scene(const std::string& sceneName);
	Scene(const Scene&) = delete;
	Scene& operator=(const Scene&) = delete;

    void setBillboards(std::shared_ptr<const Billboards> batch) { billboards_ = std::move(batch); }
    const std::shared_ptr<const Billboards>& billboards() const { return billboards_; }
	void setEnvironmentHdrPath(const std::string& path) { environmentHdrPath_ = path; }
	const std::string& getEnvironmentHdrPath() const { return environmentHdrPath_; }
	static std::unique_ptr<SceneNode> instantiateModel(const ModelAsset& asset);
	// 借用当前实例的播放状态。参数可为实例根或仍挂在该实例内的导入节点。
	// 发布播放状态、结束预览或移除实例后，须按节点身份重新查询。
	const ModelPlayback* modelPlayback(SceneNode::Id node) const;
	SceneNode::Id modelPlaybackRootId(SceneNode::Id node) const;
	// 返回仍与来源模型绑定的形变槽。拆出模型树的节点没有挂接。
	std::optional<ModelMeshAttachment> modelMorphAttachment(SceneNode::Id node, Mesh::SlotId slot) const;
	SceneNode* findModelNode(SceneNode::Id root, std::size_t sourceIndex) const;
	// 播放命令以秒计时。跳转和切片会标记运动不连续；无效候选保留当前状态及姿态。
	bool setModelPlayback(SceneNode::Id root, ModelPlaybackState next);
    // 固定时间采集只覆盖显示姿态，保留文档内的片段、播放位置及所有手动权重。
    bool samplePlaybackAt(SceneNode::Id root, double seconds);
    // 在同一场景的设备线程上先采样候选，整批校验后才交换。期间不得移除根或更换模型来源。
    class PreparedPlayback {
        friend class Scene;
        SceneNode::Id root_;
        std::unique_ptr<ModelPlayback> value_;
        PreparedPlayback(SceneNode::Id root, std::unique_ptr<ModelPlayback> value)
            : root_(root), value_(std::move(value)) {}
    };
    // 不传新配置时保留原始播放器，包括固定时间采集的临时显示姿态，用于取消编辑。
    std::optional<PreparedPlayback> preparePlayback(SceneNode::Id root, std::optional<ModelPlaybackState> state = {});
    bool publishPlayback(PreparedPlayback&& candidate);
	bool stepModelPlayback(SceneNode::Id root, double elapsedSeconds);
	std::size_t advanceModelPlaybacks(double elapsedSeconds, SceneNode::Id frozenRoot = 0);
	// 返回值是当前实例的网格局部形变，包含节点级 morph 权重。
	std::optional<MeshPose> modelMeshPose(const SceneNode& node, const Mesh& mesh) const;
	// 延迟挂接时重新查找父节点。父标识为零表示场景根，场景更换或父节点移除时拒绝。
	bool attachModel(const ModelAsset& asset, std::uint64_t sceneId, SceneNode::Id parentId = 0);
	// 主线程在版本发布后调用。仅替换能可靠匹配的网格和材质，返回更新的实例网格数。
	std::size_t refreshModel(const ModelAsset& asset);
	void createModel(const std::string& modelPath, AssetManager& assets);
	// 返回重新计算的世界矩阵数量，包含受影响的后代节点。
	std::size_t updateWorldTransforms();
	// 按场景顺序收集可见网格、灯和介质。返回前所有节点（含隐藏骨骼）的世界矩阵都已更新。
	std::vector<SceneNode*> updateAndCollectVisibleRenderNodes();
	std::uint64_t getInstanceId() const { return instanceId_; }
	// 文档在整批网格修改发布后通知一次。各视图独立识别编辑前的历史，撤销也视为一次修改。
	void notifyMeshEdit() { ++meshEditRevision_; }
	std::uint64_t meshEditRevision() const { return meshEditRevision_; }
	// 双面几何拾取，忽略贴图透明度。射线起点和方向均在世界空间，方向不必归一化。
	std::optional<MeshHit> pickRay(const glm::dvec3& origin, const glm::dvec3& direction);
	// 视口左上角为原点，距离从近裁剪面量起。无 CPU 几何的实例不参与精确拾取。
	std::optional<MeshHit> pickFace(const CameraView& view, const glm::vec2& point,
		const glm::vec2& viewportSize);
	std::optional<MeshHit> pickViewport(const CameraView& view, const glm::vec2& point, const glm::vec2& viewportSize);
	SceneNode* pickObject(const Camera& camera, float mouseX, float mouseY,
		int viewportWidth, int viewportHeight, Mesh** pickedMesh = nullptr);
	SceneNode* pickObject(const CameraView& view, const glm::vec2& point,
		const glm::vec2& viewportSize, Mesh** pickedMesh = nullptr);
	// 成功时移交所有权。拒绝操作时，传入的 unique_ptr 仍持有原对象。
	// 父节点传 nullptr 表示挂到场景根节点。
	bool attach(std::unique_ptr<SceneNode>&& node, SceneNode* parent = nullptr);
	// 让撤销恢复的节点回到指定兄弟之前。只调整同一父节点下的顺序，不变更局部变换。
	bool moveBefore(SceneNode& node, SceneNode& sibling);
	// 重新指定父节点时保留节点的局部变换。
	bool reparent(SceneNode* node, SceneNode* parent = nullptr);

    // 复制完整子树，返回尚未挂接的独立对象。几何和基础材质共享，播放器改绑到新节点。
    // 跨越子树边界的动画引用不能复制。
    std::unique_ptr<SceneNode> copySubtree(const SceneNode& source) const;

    // 完整层级，零表示场景根。同父对象在表中出现的次序就是显示次序。
    struct Link {
        SceneNode::Id node, parent;
        bool operator==(const Link& other) const { return node == other.node && parent == other.parent; }
    };
    using Hierarchy = std::vector<Link>;
    Hierarchy hierarchy() const;
    // 校验完整性、环和模型动画归属后才换树。节点与网格的地址、身份不变。
    bool setHierarchy(const Hierarchy& links);
	std::unique_ptr<SceneNode> detach(SceneNode* node);
	// 按标识在当前场景树中查找，返回的指针仅供借用。
	SceneNode* findNode(SceneNode::Id id) const;
    // 在根下创建可编辑灯节点。位置为世界米，方向从光源指向受光区，节点由场景持有。
    SceneNode& addDirectionalLight(glm::vec3 direction, glm::vec3 color, float intensity);
    SceneNode& addPointLight(glm::vec3 position, glm::vec3 color, float intensity);
    SceneNode& addSpotLight(glm::vec3 position, glm::vec3 direction, glm::vec3 color, float intensity);
	const std::vector<std::unique_ptr<SceneNode>>& getRootChildren() const { return root_->getChildren(); }
	std::vector<SceneNode*> getMeshNodes() const;
	std::vector<SceneNode*> getVisibleMeshNodes() const;
	std::vector<SceneNode*> getVisibleRenderNodes() const;
	bool isVisibleInHierarchy(const SceneNode* node) const;
	// 使用已同步的世界矩阵。指定槽时只查询该槽，省略时合并可见子树。
	Bounds visibleWorldBounds(const SceneNode& node, const Mesh* mesh = nullptr) const;
	// 使用已同步的世界矩阵，只合并当前节点自己的可见网格。灯雾和子节点由调用方单独处理。
	Bounds visibleNodeMeshBounds(const SceneNode& node) const;

private:
	std::unique_ptr<SceneNode> root_;
	const std::uint64_t instanceId_;
	std::uint64_t meshEditRevision_ = 0;
	std::unordered_map<SceneNode::Id, SceneNode*> nodesById_;
	// 非拥有索引。只在子树挂接与分离时改变，播放状态替换不改变所属节点。
	std::unordered_map<SceneNode::Id, SceneNode*> playbackRoots_;
	bool stepPlayback(SceneNode& node, double elapsedSeconds);
	void unindexSubtree(SceneNode& node);
	bool owns(const SceneNode* node) const;
	static std::unique_ptr<SceneNode> instantiateModelNode(const ModelNodeAsset& node, const ModelAsset& asset,
		std::vector<SceneNode*>* playbackNodes);
	const SceneNode* modelPlaybackRoot(const SceneNode& node) const;
	void syncSampledLocal(SceneNode& node);
	void applyModelPose(SceneNode& root);
	Bounds visibleMeshWorldBounds(const SceneNode& node, const Mesh& mesh) const;
	Bounds collectMeshBounds(const SceneNode& node, bool includeChildren) const;
	// 仅供已经验证归属或直接遍历节点自身槽的路径调用。
	friend RenderFrameInput extractRenderFrameInput(Scene& scene, SceneMotion motion);
	// 仅在一次场景提取内借用节点和蒙皮。连续部件可共用上一次成功计算的关节矩阵。
	struct ModelMatrices {
		std::unordered_map<const SceneNode*, glm::dmat4> transforms;
		const SceneNode* root = nullptr;
		const MeshDeformation* skin = nullptr;
		glm::dmat4 meshTransform{1.};
		std::vector<glm::mat4> palette;
	};
	std::optional<MeshPose> meshPoseForMember(const SceneNode& node, const Mesh& mesh, ModelMatrices* matrices = nullptr) const;
	std::optional<MeshHit> pickInView(const CameraView& view, const glm::vec2& point, const glm::vec2& viewportSize,
		bool allowDeformedBounds);
	std::optional<MeshHit> pickRay(const glm::dvec3& origin, const glm::dvec3& direction, bool allowDeformedBounds);
	std::size_t updateWorldTransform(SceneNode& node, const glm::mat4& parentWorld, bool parentChanged,
		std::vector<SceneNode*>* visible = nullptr);
	static void collectRenderNodes(SceneNode* node, std::vector<SceneNode*>& objects, bool visibleOnly, bool includeComponents);
    std::shared_ptr<const Billboards> billboards_;
	std::string environmentHdrPath_;
};

NAMESPACE_END
