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
        MaterialInstance& ensureMaterialInstance() {
            if (!materialInstance) {
                materialInstance.reset(new MaterialInstance(materialAsset));
            }
            return *materialInstance;
        }
        bool setMaterialOverride(std::string_view id, const MaterialValue& value) {
            if (materialInstance) return materialInstance->overrides.set(id, value);
            auto instance = std::make_shared<MaterialInstance>(materialAsset);
            if (!instance->overrides.set(id, value)) return false;
            materialInstance = std::move(instance);
            return true;
        }
        bool hasMaterialOverrides() const {
            return materialInstance && !materialInstance->overrides.empty();
        }
        void resetMaterialInstance() { materialInstance.reset(); }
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
