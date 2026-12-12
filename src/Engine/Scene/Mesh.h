#pragma once

#include <Base/Constants.h>
#include <Base/Bounds.h>
#include <Assets/MaterialSchema.h>
#include<string>
#include<memory>

NAMESPACE_START

class MeshResource;
struct MeshAsset;

    class Mesh
    {
    public:
        Bounds localBounds;
        bool hasNormals = false;
        bool hasTexCoords = false;
        bool hasTangents = false;
        std::string name;
        // 基础材质来自共享 ModelAsset；实例覆盖仅在用户实际编辑时创建。
        std::shared_ptr<MaterialAsset> materialAsset;
        std::shared_ptr<MaterialInstance> materialInstance;
        std::shared_ptr<MaterialAsset> effectiveMaterialAsset() const {
            if (materialAsset || !materialInstance) return materialAsset;
            return materialInstance->baseMaterial;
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
        // 导入实例保留其来源网格，脱离场景树后仍可使用；程序化网格可留空。
        std::shared_ptr<const MeshAsset> source;
        // 多个实例共用同一份几何资源。
        std::shared_ptr<MeshResource> resource;
        bool castShadows = true;
        bool receiveShadows = true;
         
    };


NAMESPACE_END
