#pragma once

#include <algorithm>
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

struct MaterialUV {
    // 归一化纹理坐标。先缩放，再绕原点逆时针旋转（弧度），最后平移。
    unsigned set = 0;
    glm::vec2 scale{1.f};
    glm::vec2 offset{0.f};
    float rotation = 0.f;

    bool operator==(const MaterialUV& other) const {
        return set == other.set && scale == other.scale && offset == other.offset && rotation == other.rotation;
    }
    bool operator!=(const MaterialUV& other) const { return !(*this == other); }
};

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

    MaterialUV baseColorUV;
    MaterialUV normalUV;
    MaterialUV specularUV;
    MaterialUV reflectionUV;
    MaterialUV metallicUV;
    MaterialUV roughnessUV;
    MaterialUV metallicRoughnessUV;
    MaterialUV occlusionUV;
    MaterialUV emissiveUV;

    glm::vec3 ambientColor = glm::vec3(0.1f);
    glm::vec3 diffuseColor = glm::vec3(1.0f);
    glm::vec3 specularColor = glm::vec3(0.04f);
    // 线性 RGB 允许保留旧材质的 HDR 值。强度是非负倍率，零强度不抹掉颜色。
    glm::vec3 emissiveColor = glm::vec3(0.0f);
    float emissiveStrength = 1.f;
    float metallic = 0.0f;
    float roughness = 1.0f;
    // 无色介质清漆的覆盖系数和感知粗糙度，范围均为 [0, 1]。零覆盖时保持单层材质。
    float clearcoat = 0.f;
    float clearcoatRoughness = 0.f;
    float shininess = 32.0f;
    float opacity = 1.0f;
    float refractiveIndex = 1.0f;
    MaterialAlphaMode alphaMode = MaterialAlphaMode::Auto;
    float alphaCutoff = 0.5f;
    float normalScale = 1.0f;
    float occlusionStrength = 1.0f;
    bool doubleSided = false;
    float weatherResponse = 1.f; // 不透明表面接收雨雪的比例，0 为完全干燥。
    // 仅影响风格化视图中的内置 Lit。地表纹理锚定世界空间，适用于静态地形。
    bool terrainDetail = false;
    bool foliageLighting = false; // 绿色树冠的包裹光与逆光，仍受方向光阴影约束。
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

    // Toon 色是直接乘入射光的线性 RGB 系数。亮部默认取普通非金属正面漫反射的 (1 - 0.04) / π。
    glm::vec3 toonLightColor{.306f};
    glm::vec3 toonShadowColor{.037f, .037f, .055f};
    glm::vec3 toonHighlightColor{.04f};
    glm::vec3 toonRimColor{0.f};
    // 明暗与高光阈值均使用归一化点积，羽化为阈值两侧的宽度。
    float toonThreshold = .5f;
    float toonFeather = .02f;
    float toonHighlightThreshold = .93f;
    float toonRimThreshold = .65f;
    bool toonHalfLambert = false;
    // ramp 从左到右对应光照强度，采样中心行。面部遮罩的 R 以 .5 为中性，使用独立 UV。
    std::shared_ptr<Texture2D> toonRamp;
    std::shared_ptr<Texture2D> toonFaceMask;
    MaterialUV toonFaceUV;
    // 分阶光照不自动启用描边。宽度按显示像素计，零值关闭。
    static constexpr float maxToonOutlineWidth = 8.f;
    float toonOutlineWidth = 0.f;
    glm::vec3 toonOutlineColor{.02f, .02f, .03f};

    float effectiveToonOutlineWidth() const {
        if (shadingModel != ShadingModel::Toon || isTransparent() || !std::isfinite(toonOutlineWidth)) return 0.f;
        return std::clamp(toonOutlineWidth, 0.f, maxToonOutlineWidth);
    }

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
    // 已发布模型的只读导入值。共享编辑仅修改 material，程序化材质可不提供导入值。
    std::shared_ptr<const Material> imported;
};

NAMESPACE_END
