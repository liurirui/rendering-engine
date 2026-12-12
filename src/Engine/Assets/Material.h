#pragma once

#include <cmath>
#include <memory>
#include <string>
#include <RHI/Texture2D.h>
#include <Assets/ShaderLibrary.h>
#include <glm/glm.hpp>

NAMESPACE_START

enum class MaterialWorkflow {
    EngineDefault,
    MetallicRoughness,
    SpecularGlossiness
};

enum class ShadingModel { Lit, Toon };

enum class MaterialAlphaMode { Auto, Opaque, Mask, Blend };

class Material {
public:
    // Material 只保存材质数据。着色器程序和 OpenGL 调用由渲染层管理。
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
    float transmission = 0.0f; // 透过实体材质的光照比例，与覆盖率 opacity 独立。
    float transmissionThickness = 0.0f; // 沿表面法线的厚度，使用世界单位。
    glm::vec3 transmissionAbsorption{0.0f}; // 线性 RGB 吸收系数，单位为世界距离的倒数。
    bool weightedTransparency = false; // 粒子等可近似混合的透明材质显式启用。

    bool hasTransmission() const {
        return (alphaMode == MaterialAlphaMode::Auto || alphaMode == MaterialAlphaMode::Blend) &&
            std::isfinite(transmission) && transmission > 0.0f;
    }
    bool isTransparent() const { return alphaMode == MaterialAlphaMode::Blend ||
        (alphaMode == MaterialAlphaMode::Auto && (opacity < 0.999f || hasTransmission())); }
    bool usesWeightedTransparency() const { return weightedTransparency && isTransparent() && !hasTransmission(); }

    ShadingModel shadingModel = ShadingModel::Lit;
    MaterialWorkflow workflow = MaterialWorkflow::EngineDefault;

    static bool isSampledTexture(const Texture2D* texture) {
        return texture && hasUsage(texture->desc().usage, TextureUsage::Sampled);
    }

    bool hasDiffuseMap() const { return isSampledTexture(diffuseMap.get()); }
    bool hasNormalMap() const { return isSampledTexture(normalMap.get()); }
    bool hasSpecularMap() const { return isSampledTexture(specularMap.get()); }
    bool hasReflectionMap() const { return isSampledTexture(reflectionMap.get()); }
    bool hasMetallicMap() const { return isSampledTexture(metallicMap.get()); }
    bool hasRoughnessMap() const { return isSampledTexture(roughnessMap.get()); }
    bool hasMetallicRoughnessMap() const { return isSampledTexture(metallicRoughnessMap.get()); }
    bool hasAoMap() const { return isSampledTexture(aoMap.get()); }
    bool hasEmissiveMap() const { return isSampledTexture(emissiveMap.get()); }
    bool hasHeightMap() const { return isSampledTexture(heightMap.get()); }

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

inline const Material& resolveMaterial(const MaterialAsset* asset, const MaterialInstance* instance) {
    if (instance) return instance->material;
    if (asset) return asset->material;
    static const Material defaultMaterial;
    return defaultMaterial;
}

NAMESPACE_END
