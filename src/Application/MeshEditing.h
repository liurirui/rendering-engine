#pragma once

#include "EditHistory.h"
#include <Assets/MeshBasis.h>
#include <Scene/Scene.h>

NAMESPACE_START

// 同一批资产可能共用所有权，仍须按所指对象区分版本。空来源也不能与失效弱引用混淆。
template<class T>
bool sameAssetVersion(const std::weak_ptr<T>& captured, const std::weak_ptr<T>& current) {
    return captured.lock() == current.lock() && !captured.owner_before(current) && !current.owner_before(captured);
}

// 以原始网格版本和稳定槽定位，允许同一槽的局部几何版本、显示级别及材质随命令改变。
class MeshTarget {
public:
    static std::optional<MeshTarget> capture(const Scene& scene, const Mesh& mesh);
    static MeshTarget capture(const Scene& scene, const SceneNode& node, const Mesh& mesh);
    Mesh* resolve(Scene& scene) const;
    bool sameTarget(const MeshTarget& other) const;
    SceneNode::Id nodeId() const { return nodeId_; }

private:
    std::uint64_t sceneId_ = 0;
    SceneNode::Id nodeId_ = 0;
    Mesh::SlotId slot_ = 0;
    std::string primitiveId_;
    std::string materialSlot_;
    std::weak_ptr<const MeshAsset> source_;
};

enum class MeshEditScope { Instance, Shared };

// 共享修改作用于当前场景内引用同一几何版本的所有槽，包括隐藏槽。对象数按节点去重。
std::size_t meshUserCount(const Scene& scene, const Mesh& mesh);
bool editMeshBasis(EditHistory& history, Scene& scene, AssetManager& assets, const Mesh& mesh,
    MeshEditScope scope, MeshBasisMode mode, std::optional<std::uint32_t> face = {});

// 隔离只改变槽的可见性，不改变节点层级。撤销时恢复原先逐槽的显示状态。
bool setMeshVisible(EditHistory& history, Scene& scene, const Mesh& mesh, bool visible);
bool isolateMesh(EditHistory& history, Scene& scene, const Mesh& mesh);
bool setMeshLod(EditHistory& history, Scene& scene, const Mesh& mesh, std::size_t level);
// 可选择场景已有的基础材质，保留目标实例的显式覆盖。
bool setMeshMaterial(EditHistory& history, Scene& scene, const Mesh& mesh, std::shared_ptr<MaterialAsset> material);

NAMESPACE_END
