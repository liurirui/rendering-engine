#include "MaterialSystem.h"

#include <Assets/MaterialSchema.h>
#include <RHI/Shader.h>
#include <RHI/RenderContext.h>
#include <algorithm>
#include <cmath>

NAMESPACE_START

static bool hasDefine(const ShaderHandle& handle, const char* name) {
    return std::find(handle.defines.begin(), handle.defines.end(), name) != handle.defines.end();
}

bool MaterialSystem::usesSurfaceLighting(const ShaderHandle& handle) {
    return !hasDefine(handle, "MATERIAL_NO_SURFACE_LIGHTING");
}

void MaterialSystem::bindEnvironment(Shader& shader, const ShaderHandle& handle, float timeSeconds, float overcast) {
    if (!hasDefine(handle, "MATERIAL_VIEW_ENVIRONMENT")) return;
    const float cloudCover = std::isfinite(overcast) ? std::clamp(overcast, 0.f, 1.f) : 0.f;
    shader.setVec2("engineViewEnvironment", timeSeconds, cloudCover);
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
    // 按实例的有效材质重建受控宏，保留自定义着色器自行定义的户外效果。
    const bool builtin = handle.name == ShaderLibrary::DefaultLitShaderName();
    auto& defines = handle.defines;
    const auto drivenByMaterial = [builtin](const std::string& name) {
        if (name == "MATERIAL_NORMAL_MAP" || name == "MATERIAL_TOON") return true;
        return builtin && (name == "MATERIAL_TERRAIN_DETAIL" || name == "MATERIAL_FOLIAGE_LIGHTING");
    };
    defines.erase(std::remove_if(defines.begin(), defines.end(), drivenByMaterial), defines.end());
    if (toon) {
        defines.emplace_back("MATERIAL_TOON");
    } else if (builtin) {
        if (material.terrainDetail) defines.emplace_back("MATERIAL_TERRAIN_DETAIL");
        if (material.foliageLighting) defines.emplace_back("MATERIAL_FOLIAGE_LIGHTING");
    }
    if (supportsNormalMapping && material.hasNormalMap())
        defines.emplace_back("MATERIAL_NORMAL_MAP");
    return handle;
}

// 深度裁剪和前向着色必须采样相同的 UV、贴图与透明度。
static void bindCoverage(RenderContext& context, Shader& shader, int firstSlot,
    const Material& material, const Material* previous) {
    shader.setFloat("opacity", material.opacity);
    shader.setInt("alphaMode", material.alphaMode == MaterialAlphaMode::Mask ? 1 : (material.isTransparent() ? 2 : 0));
    shader.setFloat("alphaCutoff", material.alphaCutoff);
    shader.setBool("hasDiffuseMap", material.hasDiffuseMap());
    const auto& uv = material.baseColorUV;
    if (!previous || !(previous->baseColorUV == uv)) {
        shader.setVec3("baseColorScaleSet", uv.scale.x, uv.scale.y, static_cast<float>(uv.set));
        shader.setVec3("baseColorOffsetRotation", uv.offset.x, uv.offset.y, uv.rotation);
    }
    if (!previous) shader.setInt("diffuseMap", firstSlot);
    if (!previous || previous->diffuseMap != material.diffuseMap)
        context.bindTexture2D(firstSlot, material.hasDiffuseMap() ? material.diffuseMap.get() : nullptr);
}

// 同一阶段内材质独占这些纹理槽。换程序或首次绑定必须完整设置，包括清空未使用的槽。
static void bindMaterialMaps(RenderContext& context, Shader& shader, int firstSlot,
    const Material& material, const Material* previous) {
    const auto bindUV = [&](MaterialUV Material::*field, const char* scaleSet, const char* offsetRotation) {
        const auto& uv = material.*field;
        if (previous && previous->*field == uv) return;
        shader.setVec3(scaleSet, uv.scale.x, uv.scale.y, static_cast<float>(uv.set));
        shader.setVec3(offsetRotation, uv.offset.x, uv.offset.y, uv.rotation);
    };
    const auto bindTexture = [&](int slot, const char* name, std::shared_ptr<Texture2D> Material::*field) {
        const auto& texture = material.*field;
        if (!previous) shader.setInt(name, slot);
        if (!previous || previous->*field != texture)
            context.bindTexture2D(slot, Material::isSampledTexture(texture.get()) ? texture.get() : nullptr);
    };

    bindUV(&Material::normalUV, "normalScaleSet", "normalOffsetRotation");
    bindUV(&Material::specularUV, "specularScaleSet", "specularOffsetRotation");
    bindUV(&Material::reflectionUV, "reflectionScaleSet", "reflectionOffsetRotation");
    bindUV(&Material::metallicUV, "metallicScaleSet", "metallicOffsetRotation");
    bindUV(&Material::roughnessUV, "roughnessScaleSet", "roughnessOffsetRotation");
    bindUV(&Material::metallicRoughnessUV, "metallicRoughnessScaleSet", "metallicRoughnessOffsetRotation");
    bindUV(&Material::occlusionUV, "occlusionScaleSet", "occlusionOffsetRotation");
    bindUV(&Material::emissiveUV, "emissiveScaleSet", "emissiveOffsetRotation");

    // baseTexture 是宿主自定义着色器使用的漫反射采样器别名。
    if (!previous) shader.setInt("baseTexture", firstSlot);
    bindTexture(firstSlot + 1, "normalMap", &Material::normalMap);
    bindTexture(firstSlot + 2, "specularMap", &Material::specularMap);
    bindTexture(firstSlot + 3, "reflectionMap", &Material::reflectionMap);
    bindTexture(firstSlot + 4, "metallicMap", &Material::metallicMap);
    bindTexture(firstSlot + 5, "roughnessMap", &Material::roughnessMap);
    bindTexture(firstSlot + 6, "metallicRoughnessMap", &Material::metallicRoughnessMap);
    bindTexture(firstSlot + 7, "aoMap", &Material::aoMap);
    bindTexture(firstSlot + 8, "emissiveMap", &Material::emissiveMap);
    bindTexture(firstSlot + 9, "heightMap", &Material::heightMap);

    if (material.shadingModel != ShadingModel::Toon) return;
    bindUV(&Material::toonFaceUV, "toonFaceScaleSet", "toonFaceOffsetRotation");
    // 12–18 供环境光、阴影与透明雾使用。
    bindTexture(19, "toonRamp", &Material::toonRamp);
    bindTexture(20, "toonFaceMask", &Material::toonFaceMask);
}

static void applyMaterial(RenderContext& context, const Material& material, Shader& shader, int firstTextureSlot,
    float mipBias, const Material* previous) {
    // 由 MaterialSystem 统一将材质数据绑定到着色器的 uniform 和纹理采样器。
    shader.use();
    shader.setVec3("ambientColor", material.ambientColor);
    shader.setVec3("diffuseColor", material.diffuseColor);
    shader.setVec3("specular", material.specularColor);
    shader.setVec3("specularColor", material.specularColor);
    // 仅在绑定时合成线性 HDR 值。旧着色器和自发光遮罩共用这一份结果。
    shader.setVec3("emissiveColor", material.emissiveColor * material.emissiveStrength);
    shader.setFloat("metallic", material.metallic);
    shader.setFloat("weatherResponse", material.weatherResponse);
    shader.setFloat("roughness", material.roughness);
    shader.setFloat("clearcoat", material.clearcoat);
    shader.setFloat("clearcoatRoughness", material.clearcoatRoughness);
    shader.setFloat("shininess", material.shininess);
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

    shader.setBool("hasNormalMap", material.hasNormalMap());
    shader.setBool("hasSpecularMap", material.hasSpecularMap());
    shader.setBool("hasReflectionMap", usesSpecularGlossiness && material.hasReflectionMap());
    shader.setBool("hasMetallicMap", usesMetallicRoughness && material.hasMetallicMap());
    shader.setBool("hasRoughnessMap", usesMetallicRoughness && material.hasRoughnessMap());
    shader.setBool("hasMetallicRoughnessMap", usesMetallicRoughness && material.hasMetallicRoughnessMap());
    shader.setBool("hasAoMap", material.hasAoMap());
    shader.setBool("hasEmissiveMap", material.hasEmissiveMap());
    shader.setBool("hasHeightMap", material.hasHeightMap());

    bindCoverage(context, shader, firstTextureSlot, material, previous);
    bindMaterialMaps(context, shader, firstTextureSlot, material, previous);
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
}

void MaterialSystem::bindMaterial(RenderContext& context, const Material& material, Shader& shader, int firstTextureSlot, float mipBias) {
    applyMaterial(context, material, shader, firstTextureSlot, mipBias, nullptr);
}

bool MaterialSystem::PassBindings::bind(RenderContext& context,
    const std::shared_ptr<const Material>& snapshot, Shader& shader, Inputs inputs) {
    if (!snapshot || (material_ == snapshot && shader_ == &shader && inputs_ == inputs)) return false;
    const bool sameProgram = material_ && shader_ == &shader && inputs_ == inputs &&
        material_->shadingModel == snapshot->shadingModel;
    const auto* previous = sameProgram ? material_.get() : nullptr;
    if (inputs == Inputs::Coverage) {
        shader.use();
        bindCoverage(context, shader, 2, *snapshot, previous);
    } else {
        applyMaterial(context, *snapshot, shader, 2, mipBias_, previous);
    }
    inputs_ = inputs;
    material_ = snapshot;
    shader_ = &shader;
    return true;
}

void MaterialSystem::bindMaterialAsset(RenderContext& context, const MaterialAsset* materialAsset, Shader& shader, int firstTextureSlot) {
    bindMaterial(context, resolveMaterial(materialAsset, nullptr), shader, firstTextureSlot);
}

void MaterialSystem::bindResolvedMaterial(RenderContext& context, const MaterialAsset* materialAsset, const MaterialInstance* materialInstance,
    Shader& shader, int firstTextureSlot, float mipBias) {
    bindMaterial(context, resolveMaterial(materialAsset, materialInstance), shader, firstTextureSlot, mipBias);
}

NAMESPACE_END
