#pragma once

#include <Base/Constants.h>
#include <Base/Bounds.h>
#include <Assets/MaterialSchema.h>
#include <Assets/MeshRange.h>
#include <optional>
#include <cstdint>
#include <string>
#include <memory>
#include <utility>

NAMESPACE_START

class MeshResource;
struct MeshAsset;
struct MeshPrimitive;
struct ModelAsset;

    class Mesh
    {
    public:
        using SlotId = std::uint64_t;
        Mesh() = default;
        // 创建一个可绘制槽。具名段使用对应材质与首级范围，空段名使用整个网格。
        static std::unique_ptr<Mesh> fromAsset(const std::shared_ptr<const MeshAsset>& asset,
            const std::string& primitive = {});
        Mesh(const Mesh&) = default;
        Mesh& operator=(const Mesh&) = delete;
        // 仅挂入节点后有效。复制的网格再次挂入时取得新槽，槽号不随显示顺序变化。
        SlotId slotId() const { return slotId_; }

        // 空 primitiveId 表示整个网格。稳定名称在同一来源网格内有效，LOD 不改变材质槽。
        std::string primitiveId;
        std::string materialSlot;
        std::size_t lod = 0;
        bool selectLod(std::size_t level);
        // 具名段须与当前级别声明一致。无名的手工范围只需有效。
        bool matchesGeometryRange() const;
        // 只返回匹配的具名段。指针借用当前几何版本，跨帧持有时须同时保留 geometryAsset()。
        const MeshPrimitive* matchedPrimitive() const;
        // 缺省范围绘制整个网格。显式范围的 localBounds 须包住该段全部顶点。
        std::optional<MeshRange> range;
        bool visible = true;
        // 仅供围绕局部原点的封闭双面天空网格使用。背景随视图旋转，忽略场景放置。
        bool skybox = false;
        // 风场只改变本帧渲染姿态。局部 y=0 为根，水平位移上限为高度乘该系数。
        float windBend = 0.f;
        // 同一资源的几何内容变化时更新，帧快照按值保存此版本。
        std::uint64_t geometryRevision = 0;
        Bounds localBounds;
        std::string name;
        // 基础材质来自共享 ModelAsset；实例覆盖仅在用户实际编辑时创建。
        std::shared_ptr<MaterialAsset> materialAsset;
        std::shared_ptr<MaterialInstance> materialInstance;
        std::shared_ptr<MaterialAsset> effectiveMaterialAsset() const {
            if (materialAsset || !materialInstance) return materialAsset;
            return materialInstance->baseMaterial;
        }
        // 即使没有槽再使用原材质，仍可恢复原绑定或保存其共享参数。
        std::shared_ptr<MaterialAsset> originalMaterialAsset() const {
            return originalMaterial_ ? originalMaterial_ : effectiveMaterialAsset();
        }
        bool hasMaterialBindingOverride() const { return originalMaterial_ != nullptr; }
        // 异步请求另行保存世代，换绑或节点离场后再恢复也不能接收旧结果。
        std::uint64_t materialBindingRevision() const { return materialBindingRevision_; }
        // 调用方应预先准备好对应新基础材质的实例，保证整批发布期间不分配内存。
        void publishMaterialBinding(std::shared_ptr<MaterialAsset> asset, std::shared_ptr<MaterialInstance> instance) {
            const auto original = originalMaterialAsset();
            originalMaterial_ = original == asset ? nullptr : original;
            materialAsset = std::move(asset);
            materialInstance = std::move(instance);
            ++materialBindingRevision_;
        }
        void publishSourceMaterial(std::shared_ptr<MaterialAsset> asset, std::shared_ptr<MaterialInstance> instance) {
            publishMaterialBinding(std::move(asset), std::move(instance));
            originalMaterial_.reset();
        }
        // 可写引用只借用到下一次复制、提交或替换实例。已共享的实例在写入前分离。
        MaterialInstance& ensureMaterialInstance() {
            if (!materialInstance) {
                materialInstance = std::make_shared<MaterialInstance>(materialAsset);
            } else if (materialInstance.use_count() > 1) {
                publishMaterialOverrides(materialInstance->overrides);
            }
            return *materialInstance;
        }
        void publishMaterialOverrides(MaterialOverrides overrides) {
            auto instance = std::make_shared<MaterialInstance>(effectiveMaterialAsset());
            instance->overrides = std::move(overrides);
            materialInstance = std::move(instance);
        }
        bool setMaterialOverride(std::string_view id, const MaterialValue& value) {
            MaterialOverrides next;
            if (materialInstance) next = materialInstance->overrides;
            if (!next.set(id, value)) return false;
            publishMaterialOverrides(std::move(next));
            return true;
        }
        bool hasMaterialOverrides() const {
            return materialInstance && !materialInstance->overrides.empty();
        }
        void resetMaterialInstance() {
            materialAsset = effectiveMaterialAsset();
            materialInstance.reset();
        }
        Material resolvedMaterial() const {
            return resolveMaterial(materialAsset.get(), materialInstance.get());
        }
        // 导入和程序化实例都持有原始资产。空槽不参与绘制。
        std::shared_ptr<const MeshAsset> source;
        // 编辑版与原始来源分开保存。材质目标和文件绑定仍按 source 识别，绘制与拾取使用当前版。
        const std::shared_ptr<const MeshAsset>& geometryAsset() const {
            return editedGeometry_ ? editedGeometry_ : source;
        }
        // 仅判断当前槽是否携带导入的骨骼绑定，不求姿。所属实例由场景层级确定。
        bool hasSkinBinding() const;
        // 同拓扑编辑先检查整批槽，再发布版本和级别。失败时保留原范围、包围盒和修订号。
        bool canUseGeometry(const MeshAsset& geometry, std::size_t level) const;
        bool publishGeometry(const std::shared_ptr<const MeshAsset>& version, std::size_t level);
        bool publishGeometry(const std::shared_ptr<const MeshAsset>& version) { return publishGeometry(version, lod); }
        // 持有已发布的完整版本，使缓存清理后新实例仍能复用场景中正在编辑的共享材质。
        // 临时构造且不由 shared_ptr 托管的模型只保留 source。
        std::shared_ptr<const ModelAsset> sourceModel;
        // GPU 布局随几何版本切换。指针仅供即时查询，帧快照从 geometryAsset() 取得强引用。
        const MeshResource* gpuResource() const;
        bool castShadows = true;
        bool receiveShadows = true;

    private:
        friend class Scene;
        struct PosedBounds;
        mutable std::shared_ptr<const PosedBounds> posedBounds_;
        // 索引指向来源节点的 meshIndices。一个挂接可以生成多个材质槽。
        std::optional<std::size_t> modelAttachment_;
        friend class SceneNode;
        SlotId slotId_ = 0;
        std::shared_ptr<const MeshAsset> editedGeometry_;
        std::shared_ptr<MaterialAsset> originalMaterial_;
        std::uint64_t materialBindingRevision_ = 0;
    };


NAMESPACE_END
