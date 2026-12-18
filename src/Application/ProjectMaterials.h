#pragma once

#include "MaterialEditing.h"
#include <Assets/AssetManager.h>
#include <iosfwd>
#include <map>
#include <set>

NAMESPACE_START

// 项目文档的材质段。调用方提供文档对象槽 ID、共享子资源 ID 和未编辑的基础值。
// 绑定仅在本次场景版本内有效，重导或重建场景后须以相同的文档 ID 重新绑定。
class ProjectMaterials {
public:
    bool bind(Scene& scene, Mesh& mesh, std::string slotId, std::string assetId, const Material& base);
    bool write(std::ostream& out, Scene& scene, const AssetManager& assets) const;
    // 保存时可读回临时文件并校验依赖，不修改场景和历史。验证过程中可能填充图片缓存。
    bool validate(std::istream& in, Scene& scene, AssetManager& assets) const;
    // 读取到输入末尾，所有目标复核成功后才整体发布。失败不更改场景与历史。
    bool restore(std::istream& in, Scene& scene, AssetManager& assets, EditHistory& history) const;

private:
    friend class ProjectDocument;
    bool bind(MeshTarget target, const Mesh& mesh, std::string slotId, std::string assetId, const Material& base);
    // 限文档在同一次设备线程调用中使用。准备阶段验证到文件末尾，发布阶段不再读文件或申请资源。
    struct Prepared {
        struct Shared {
            std::shared_ptr<MaterialAsset> asset;
            Material value;
        };
        struct Local {
            Mesh* mesh;
            std::shared_ptr<MaterialAsset> asset;
            std::shared_ptr<MaterialInstance> instance;
        };
        std::string missingImage;
        std::vector<Shared> shared;
        std::vector<Local> local;
        void publish() noexcept;
    };
    enum class Format { Original, WithBindings };
    bool write(std::ostream& out, Scene& scene, const AssetManager& assets, Format format) const;
    bool prepare(std::istream& in, Scene& scene, AssetManager& assets, Format format, Prepared& result) const;

    struct Binding {
        MeshTarget target;
        std::string assetId; // 原始基础资产的文档键，换绑不会改变它。
    };
    struct Base {
        std::weak_ptr<MaterialAsset> asset;
        Material value;
    };
    std::map<std::string, Binding> slots_;
    std::map<std::string, Base> bases_;
    // 登记时快速排除未见过的槽和材质。命中后仍核对来源版本或弱引用，地址本身不表示所有权。
    std::set<std::pair<SceneNode::Id, Mesh::SlotId>> registeredSlots_;
    std::set<const MaterialAsset*> registeredAssets_;
};

NAMESPACE_END
