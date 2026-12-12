#pragma once

#include "EditHistory.h"
#include <Scene/Scene.h>

NAMESPACE_START

// 比较历史状态时，同一分量的两个 NaN 视为相同。新输入仍由 schema 严格校验。
bool sameMaterialValue(const MaterialValue& a, const MaterialValue& b);

enum class MaterialScope { Instance, Shared };

// 目标只在捕获时的场景和资产版本内有效。运行时弱引用用于拒绝重导后的迟到操作。
class MaterialTarget {
public:
    static std::optional<MaterialTarget> capture(const Scene& scene, const Mesh& mesh, MaterialScope scope);
    Mesh* resolve(Scene& scene) const;
    bool sameTarget(const MaterialTarget& other) const;
    MaterialScope scope() const { return scope_; }
    // 导入器生成的完整材质子资源键。程序化和歧义来源允许会话内编辑，不能据空键跨版本匹配。
    const std::string& assetKey() const { return assetKey_; }
    // 返回本场景引用该资产的节点，包含隐藏对象。同一对象多个槽只计一次。
    std::vector<SceneNode::Id> affectedNodes(Scene& scene) const;

private:
    MaterialTarget() = default;
    std::uint64_t sceneId_ = 0;
    SceneNode::Id nodeId_ = 0;
    std::size_t slot_ = 0;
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

NAMESPACE_END
