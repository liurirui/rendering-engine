#include "MaterialSystem.h"

#include <Assets/MaterialSchema.h>
#include <RHI/Shader.h>
#include <RHI/RenderContext.h>
#include <algorithm>

NAMESPACE_START

bool MaterialSystem::PassBindings::bind(RenderContext& context,
    const std::shared_ptr<const Material>& snapshot, Shader& shader) {
    if (!snapshot || (material_ == snapshot && shader_ == &shader)) return false;
    MaterialSystem::bindMaterial(context, *snapshot, shader, 2, mipBias_);
    material_ = snapshot;
    shader_ = &shader;
    return true;
}

ShaderHandle MaterialSystem::resolveShaderHandle(const MaterialAsset* materialAsset,
    const MaterialInstance* materialInstance, bool supportsNormalMapping) {
    if (!materialAsset && materialInstance) materialAsset = materialInstance->baseMaterial.get();
    return resolveShaderHandle(materialAsset, resolveMaterial(materialAsset, materialInstance), supportsNormalMapping);
}

ShaderHandle MaterialSystem::resolveShaderHandle(const MaterialAsset* materialAsset,
    const Material& material, bool supportsNormalMapping) {
    ShaderHandle handle = materialAsset && materialAsset->shader.isValid()
        ? materialAsset->shader : ShaderHandle(ShaderLibrary::DefaultLitShaderName());
    // Toon 使用内置前向技术及其遮罩、深度和形变变体。
    const bool toon = material.shadingModel == ShadingModel::Toon;
    if (toon && handle.name != ShaderLibrary::DefaultLitShaderName())
        handle = ShaderHandle(ShaderLibrary::DefaultLitShaderName());
    // 选择着色器变体和绑定 uniform 时使用同一份已解析的材质数据。
    auto& defines = handle.defines;
    defines.erase(std::remove_if(defines.begin(), defines.end(), [](const auto& define) {
        return define == "MATERIAL_NORMAL_MAP" || define == "MATERIAL_TOON";
    }), defines.end());
    if (toon) defines.emplace_back("MATERIAL_TOON");
    if (handle.name == ShaderLibrary::DefaultLitShaderName()) {
        // 户外变体由有效材质决定，允许实例覆盖关闭基材质上的效果。
        defines.erase(std::remove_if(defines.begin(), defines.end(), [](const auto& define) {
            return define == "MATERIAL_TERRAIN_DETAIL" || define == "MATERIAL_FOLIAGE_LIGHTING";
        }), defines.end());
        if (!toon && material.terrainDetail) defines.emplace_back("MATERIAL_TERRAIN_DETAIL");
        if (!toon && material.foliageLighting) defines.emplace_back("MATERIAL_FOLIAGE_LIGHTING");
    }
    if (supportsNormalMapping && material.hasNormalMap())
        defines.emplace_back("MATERIAL_NORMAL_MAP");
    return handle;
}

static void bindMaterialTexture(RenderContext& context, const std::shared_ptr<Texture2D>& texture,
    Shader& shader, const char* uniformName, int& slot) {
    context.bindTexture2D(slot, Material::isSampledTexture(texture.get()) ? texture.get() : nullptr);
    shader.setInt(uniformName, slot++);
}

static void bindUV(Shader& shader, const MaterialUV& uv, const char* scaleSet, const char* offsetRotation) {
    shader.setVec3(scaleSet, uv.scale.x, uv.scale.y, static_cast<float>(uv.set));
    shader.setVec3(offsetRotation, uv.offset.x, uv.offset.y, uv.rotation);
}

void MaterialSystem::bindMaterial(RenderContext& context, const Material& material, Shader& shader, int firstTextureSlot, float mipBias) {
    // 由 MaterialSystem 统一将材质数据绑定到着色器的 uniform 和纹理采样器。
    shader.use();
    shader.setVec3("ambientColor", material.ambientColor);
    shader.setVec3("diffuseColor", material.diffuseColor);
    shader.setVec3("specular", material.specularColor);
    shader.setVec3("specularColor", material.specularColor);
    // 仅在绑定时合成线性 HDR 值。旧着色器和自发光遮罩共用这一份结果。
    shader.setVec3("emissiveColor", material.emissiveColor * material.emissiveStrength);
    shader.setFloat("metallic", material.metallic);
    shader.setFloat("roughness", material.roughness);
    shader.setFloat("clearcoat", material.clearcoat);
    shader.setFloat("clearcoatRoughness", material.clearcoatRoughness);
    shader.setFloat("shininess", material.shininess);
    shader.setFloat("opacity", material.opacity);
    shader.setInt("alphaMode", material.alphaMode == MaterialAlphaMode::Mask ? 1 : (material.isTransparent() ? 2 : 0));
    shader.setFloat("alphaCutoff", material.alphaCutoff);
    shader.setFloat("materialMipBias", mipBias);
    shader.setFloat("normalScale", material.normalScale);
    shader.setFloat("occlusionStrength", material.occlusionStrength);
    const auto nonNegative = [](float value) { return std::isfinite(value) ? std::max(value, 0.0f) : 0.0f; };
    shader.setFloat("transmission", material.hasTransmission() ? std::min(material.transmission, 1.0f) : 0.0f);
    shader.setFloat("transmissionIor", std::clamp(nonNegative(material.refractiveIndex), 1.0f, 3.0f));
    shader.setFloat("transmissionThickness", nonNegative(material.transmissionThickness));
    shader.setVec3("transmissionAbsorption", nonNegative(material.transmissionAbsorption.r),
        nonNegative(material.transmissionAbsorption.g), nonNegative(material.transmissionAbsorption.b));
    shader.setBool("doubleSided", material.doubleSided);
    const bool usesMetallicRoughness = material.workflow == MaterialWorkflow::MetallicRoughness;
    const bool usesSpecularGlossiness = material.workflow == MaterialWorkflow::SpecularGlossiness;
    shader.setBool("usesSpecularGlossinessWorkflow", usesSpecularGlossiness);

    shader.setBool("hasDiffuseMap", material.hasDiffuseMap());
    shader.setBool("hasNormalMap", material.hasNormalMap());
    shader.setBool("hasSpecularMap", material.hasSpecularMap());
    shader.setBool("hasReflectionMap", usesSpecularGlossiness && material.hasReflectionMap());
    shader.setBool("hasMetallicMap", usesMetallicRoughness && material.hasMetallicMap());
    shader.setBool("hasRoughnessMap", usesMetallicRoughness && material.hasRoughnessMap());
    shader.setBool("hasMetallicRoughnessMap", usesMetallicRoughness && material.hasMetallicRoughnessMap());
    shader.setBool("hasAoMap", material.hasAoMap());
    shader.setBool("hasEmissiveMap", material.hasEmissiveMap());
    shader.setBool("hasHeightMap", material.hasHeightMap());

    bindUV(shader, material.baseColorUV, "baseColorScaleSet", "baseColorOffsetRotation");
    bindUV(shader, material.normalUV, "normalScaleSet", "normalOffsetRotation");
    bindUV(shader, material.specularUV, "specularScaleSet", "specularOffsetRotation");
    bindUV(shader, material.reflectionUV, "reflectionScaleSet", "reflectionOffsetRotation");
    bindUV(shader, material.metallicUV, "metallicScaleSet", "metallicOffsetRotation");
    bindUV(shader, material.roughnessUV, "roughnessScaleSet", "roughnessOffsetRotation");
    bindUV(shader, material.metallicRoughnessUV, "metallicRoughnessScaleSet", "metallicRoughnessOffsetRotation");
    bindUV(shader, material.occlusionUV, "occlusionScaleSet", "occlusionOffsetRotation");
    bindUV(shader, material.emissiveUV, "emissiveScaleSet", "emissiveOffsetRotation");

    int slot = firstTextureSlot;
    // 保留漫反射采样器的别名，供宿主注册的渲染技术使用。
    shader.setInt("baseTexture", firstTextureSlot);
    bindMaterialTexture(context, material.diffuseMap, shader, "diffuseMap", slot);
    bindMaterialTexture(context, material.normalMap, shader, "normalMap", slot);
    bindMaterialTexture(context, material.specularMap, shader, "specularMap", slot);
    bindMaterialTexture(context, material.reflectionMap, shader, "reflectionMap", slot);
    bindMaterialTexture(context, material.metallicMap, shader, "metallicMap", slot);
    bindMaterialTexture(context, material.roughnessMap, shader, "roughnessMap", slot);
    bindMaterialTexture(context, material.metallicRoughnessMap, shader, "metallicRoughnessMap", slot);
    bindMaterialTexture(context, material.aoMap, shader, "aoMap", slot);
    bindMaterialTexture(context, material.emissiveMap, shader, "emissiveMap", slot);
    bindMaterialTexture(context, material.heightMap, shader, "heightMap", slot);

    if (material.shadingModel != ShadingModel::Toon) return;
    shader.setVec3("toonLightColor", material.toonLightColor);
    shader.setVec3("toonShadowColor", material.toonShadowColor);
    shader.setVec3("toonHighlightColor", material.toonHighlightColor);
    shader.setVec3("toonRimColor", material.toonRimColor);
    shader.setFloat("toonThreshold", material.toonThreshold);
    shader.setFloat("toonFeather", material.toonFeather);
    shader.setFloat("toonHighlightThreshold", material.toonHighlightThreshold);
    shader.setFloat("toonRimThreshold", material.toonRimThreshold);
    shader.setBool("toonHalfLambert", material.toonHalfLambert);
    shader.setBool("hasToonRamp", Material::isSampledTexture(material.toonRamp.get()));
    shader.setBool("hasToonFaceMask", Material::isSampledTexture(material.toonFaceMask.get()));
    bindUV(shader, material.toonFaceUV, "toonFaceScaleSet", "toonFaceOffsetRotation");
    // 12–18 供环境光、阴影与透明雾使用。
    int toonSlot = 19;
    bindMaterialTexture(context, material.toonRamp, shader, "toonRamp", toonSlot);
    bindMaterialTexture(context, material.toonFaceMask, shader, "toonFaceMask", toonSlot);
}

void MaterialSystem::bindMaterialAsset(RenderContext& context, const MaterialAsset* materialAsset, Shader& shader, int firstTextureSlot) {
    bindMaterial(context, resolveMaterial(materialAsset, nullptr), shader, firstTextureSlot);
}

void MaterialSystem::bindResolvedMaterial(RenderContext& context, const MaterialAsset* materialAsset, const MaterialInstance* materialInstance,
    Shader& shader, int firstTextureSlot, float mipBias) {
    bindMaterial(context, resolveMaterial(materialAsset, materialInstance), shader, firstTextureSlot, mipBias);
}

NAMESPACE_END
