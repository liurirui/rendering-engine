#pragma once

#include"Constants.h"
#include "Bounds.h"
#include "Material.h"
#include<glm/vec3.hpp>
#include<glm/vec2.hpp>
#include<string>
#include<memory>

NAMESPACE_START

class MeshResource;

    class Mesh
    {
    public:
        // Mesh 是场景实例级对象：Transform/Material 属于实例，GPU 几何通过 resource 共享。
        struct Vertex {
            glm::vec3 position;
            glm::vec3 normal;
            glm::vec2 texCoords;
            glm::vec3 tangent;
            glm::vec3 bitangent;
        };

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
            if (materialInstance) return materialInstance->material;
            if (materialAsset) return materialAsset->material;
            static const Material defaultMaterial;
            return defaultMaterial;
        }
        // Multiple instances share the same geometry resource.
        std::shared_ptr<MeshResource> resource;
        bool castShadows = true;
        bool receiveShadows = true;
         
    };


NAMESPACE_END
