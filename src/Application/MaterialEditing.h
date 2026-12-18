#pragma once

#include "MeshEditing.h"

NAMESPACE_START

enum class MaterialScope { Instance, Shared };

// 目标只在捕获时的场景和资产版本内有效。运行时弱引用用于拒绝重导后的迟到操作。
class MaterialTarget {
public:
    static std::optional<MaterialTarget> capture(const Scene& scene, const Mesh& mesh, MaterialScope scope);
    // 已定位的槽仍需核对场景和来源版本。材质以本次捕获时的实际绑定为准。
    static std::optional<MaterialTarget> capture(Scene& scene, const MeshTarget& slot, MaterialScope scope);
    Mesh* resolve(Scene& scene) const;
    bool sameTarget(const MaterialTarget& other) const;
    SceneNode::Id nodeId() const { return mesh_.nodeId(); }
    MaterialScope scope() const { return scope_; }
    // 导入器生成的完整材质子资源键。程序化和歧义来源允许会话内编辑，不能据空键跨版本匹配。
    const std::string& assetKey() const { return assetKey_; }
    // 返回本场景引用该资产的节点，包含隐藏对象。同一对象多个槽只计一次。
    std::vector<SceneNode::Id> affectedNodes(Scene& scene) const;

private:
    MaterialTarget() = default;
    static std::optional<MaterialTarget> fromSlot(const MeshTarget& slot, const Mesh& mesh, MaterialScope scope);
    MeshTarget mesh_;
    std::string assetKey_;
    MaterialScope scope_ = MaterialScope::Instance;
    std::weak_ptr<MaterialAsset> asset_;
};

// value 缺省表示重置实例单项，MaterialTexture{} 表示显式清空。
// 一批修改作为一条命令执行，不接受重复参数、非法值或无实际变化的操作。
struct MaterialEdit {
    std::string id;
    std::optional<MaterialValue> value;
};

bool editMaterial(EditHistory& history, Scene& scene, const MaterialTarget& target,
    const std::vector<MaterialEdit>& edits, bool continueGesture = false);
bool resetMaterialOverrides(EditHistory& history, Scene& scene, const MaterialTarget& target);

// 文档内一次连续手势仅编辑一个参数。多选只写实例覆盖，禁止共享和局部作用域混用。
class MaterialPreview {
public:
    MaterialPreview(const MaterialPreview&) = delete;
    ~MaterialPreview();
    bool active() const { return bool(batch_); }
    bool update(const std::vector<MaterialTarget>& targets, std::string_view id, const MaterialValue& value);
    bool finish(bool commit);

private:
    friend class ProjectDocument;
    MaterialPreview(Scene& scene, EditHistory& history);
    struct Batch;
    std::unique_ptr<Batch> batch_;
    Scene& scene_;
    EditHistory& history_;
};

NAMESPACE_END
