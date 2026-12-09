#pragma once

#include <Base/Constants.h>
#include <Base/Bounds.h>
#include <Assets/Material.h>
#include<string>
#include<memory>

NAMESPACE_START

class MeshResource;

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
        void resetMaterialInstance() { materialInstance.reset(); }
        const Material& resolvedMaterial() const {
            return resolveMaterial(materialAsset.get(), materialInstance.get());
        }
        // Multiple instances share the same geometry resource.
        std::shared_ptr<MeshResource> resource;
        bool castShadows = true;
        bool receiveShadows = true;
         
    };


NAMESPACE_END
