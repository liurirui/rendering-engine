#pragma once

#include "WorkbenchSelection.h"
#include "WorkbenchInput.h"
#include "MeshEditing.h"

NAMESPACE_START

class ProjectDocument;

// 对应 Transform 的运行时编辑层，旋转使用角度。导入矩阵与动画采样始终留在原节点。
struct NodeTransform {
    explicit NodeTransform(const SceneNode& node);
    glm::vec3 position, rotation, scale;
    bool visible;
    bool operator==(const NodeTransform& other) const;
    bool valid() const;
    void write(SceneNode& node) const;
};

// 仅解编辑矩阵，保留来源和当前动画采样。剪切、奇异或非仿射父变换不能保持世界姿态。
std::optional<NodeTransform> keepWorldTransform(const SceneNode& node, const glm::mat4& newParent);

enum class TransformAxisSpace { World, Local };
// 以主选的世界矩阵构造正交操作轴，排除非均匀缩放造成的轴长差异。
std::optional<glm::mat3> transformAxes(const SceneNode& primary, TransformAxisSpace space);

struct TransformDelta {
    TransformTool tool;
    glm::vec3 pivot, axis; // 世界坐标，轴为单位向量。缩放时零向量表示等比。
    float amount; // 平移米数、旋转角度或缩放倍数。
    bool snap;
};

class ProjectTransforms {
public:
    ProjectTransforms(const ProjectTransforms&) = delete;
    bool active() const { return !entries_.empty(); }
    bool begin(const std::vector<SelectionItem>& targets);
    // 视口与检查器共用放置目标。原始选择保留槽和层级校验，视口手势还要求可见。
    bool beginPlacement(const std::vector<SelectionItem>& selection);
    bool previewPlacementLocal(SelectionItem source, const NodeTransform& value);
    bool matches(const std::vector<SelectionItem>& targets) const;
    // 每次都从按下时的状态计算，失败自动取消整组预览。
    bool preview(const TransformDelta& delta);
    bool previewLocal(SelectionItem target, const NodeTransform& value);
    bool finish(bool commit);
    bool setVisible(SceneNode& node, bool visible);

private:
    friend class ProjectDocument;
    ProjectTransforms(ProjectDocument& document, Scene& scene) : document_(document), scene_(scene) {}
    struct Entry {
        SelectionItem target;
        std::optional<MeshTarget> slot;
        std::vector<SceneNode::Id> parents;
        NodeTransform before, current;
        glm::mat4 parentWorld, editMatrix;
        bool root, managed;
        bool matches(Scene& scene, const NodeTransform& expected) const;
    };
    struct Command;
    bool valid() const;
    bool validWorldTargets() const;
    std::size_t selectionCount_ = 0;
    bool worldGesture_ = false;
    bool cancel();
    bool show(const std::vector<NodeTransform>& next);
    ProjectDocument& document_;
    Scene& scene_;
    std::vector<Entry> entries_;
};

NAMESPACE_END
