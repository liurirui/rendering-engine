#pragma once

#include <memory>
#include <string>
#include <Base/Texture2D.h>
#include <Base/ShaderLibrary.h>
#include <glm/glm.hpp>

NAMESPACE_START

enum class MaterialWorkflow {
    EngineDefault,
    MetallicRoughness,
    SpecularGlossiness
};

enum class MaterialAlphaMode { Auto, Opaque, Mask, Blend };

class Material {
public:
    // Material 是纯材质数据，不持有具体 Shader program，也不直接调用 OpenGL。
    std::string name;

    std::shared_ptr<Texture2D> diffuseMap;
    std::shared_ptr<Texture2D> normalMap;
    std::shared_ptr<Texture2D> specularMap;
    std::shared_ptr<Texture2D> reflectionMap;
    std::shared_ptr<Texture2D> metallicMap;
    std::shared_ptr<Texture2D> roughnessMap;
    std::shared_ptr<Texture2D> metallicRoughnessMap;
    std::shared_ptr<Texture2D> aoMap;
    std::shared_ptr<Texture2D> emissiveMap;
    std::shared_ptr<Texture2D> heightMap;

    glm::vec3 ambientColor = glm::vec3(0.1f);
    glm::vec3 diffuseColor = glm::vec3(1.0f);
    glm::vec3 specularColor = glm::vec3(0.04f);
    glm::vec3 emissiveColor = glm::vec3(0.0f);
    float metallic = 0.0f;
    float roughness = 1.0f;
    float shininess = 32.0f;
    float opacity = 1.0f;
    float refractiveIndex = 1.0f;
    MaterialAlphaMode alphaMode = MaterialAlphaMode::Auto;
    float alphaCutoff = 0.5f;
    float normalScale = 1.0f;
    float occlusionStrength = 1.0f;
    bool doubleSided = false;
    bool isTransparent() const { return alphaMode == MaterialAlphaMode::Blend ||
        (alphaMode == MaterialAlphaMode::Auto && opacity < 0.999f); }

    MaterialWorkflow workflow = MaterialWorkflow::EngineDefault;

    bool hasDiffuseMap() const { return diffuseMap && diffuseMap->isValid(); }
    bool hasNormalMap() const { return normalMap && normalMap->isValid(); }
    bool hasSpecularMap() const { return specularMap && specularMap->isValid(); }
    bool hasReflectionMap() const { return reflectionMap && reflectionMap->isValid(); }
    bool hasMetallicMap() const { return metallicMap && metallicMap->isValid(); }
    bool hasRoughnessMap() const { return roughnessMap && roughnessMap->isValid(); }
    bool hasMetallicRoughnessMap() const { return metallicRoughnessMap && metallicRoughnessMap->isValid(); }
    bool hasAoMap() const { return aoMap && aoMap->isValid(); }
    bool hasEmissiveMap() const { return emissiveMap && emissiveMap->isValid(); }
    bool hasHeightMap() const { return heightMap && heightMap->isValid(); }

    void setDiffuseMap(std::shared_ptr<Texture2D> diffuse) { diffuseMap = diffuse; }
    void setNormalMap(std::shared_ptr<Texture2D> normal) { normalMap = normal; }
    void setSpecularMap(std::shared_ptr<Texture2D> specular) { specularMap = specular; }
    void setReflectionMap(std::shared_ptr<Texture2D> reflection) { reflectionMap = reflection; }
    void setMetallicMap(std::shared_ptr<Texture2D> metallicTexture) { metallicMap = metallicTexture; }
    void setRoughnessMap(std::shared_ptr<Texture2D> roughnessTexture) { roughnessMap = roughnessTexture; }
    void setMetallicRoughnessMap(std::shared_ptr<Texture2D> metallicRoughnessTexture) { metallicRoughnessMap = metallicRoughnessTexture; }
    void setAoMap(std::shared_ptr<Texture2D> ao) { aoMap = ao; }
    void setEmissiveMap(std::shared_ptr<Texture2D> emissive) { emissiveMap = emissive; }
    void setHeightMap(std::shared_ptr<Texture2D> height) { heightMap = height; }
};

struct MaterialAsset {
    // ShaderHandle 只表达资源引用；Shader 查找和绑定由 Renderer/MaterialSystem 完成。
    std::string name;
    ShaderHandle shader = ShaderHandle(ShaderLibrary::DefaultLitShaderName());
    Material material;
};

// MaterialAsset 是导入后可被多个模型实例共享的基础数据。MaterialInstance 属于单个
// 场景 Mesh：第一次编辑时从基础材质复制一份，避免 Inspector 修改污染其他实例。
struct MaterialInstance {
    std::shared_ptr<MaterialAsset> baseMaterial;
    Material material;

    explicit MaterialInstance(const std::shared_ptr<MaterialAsset>& base = nullptr)
        : baseMaterial(base), material(base ? base->material : Material()) {
    }
};

NAMESPACE_END
