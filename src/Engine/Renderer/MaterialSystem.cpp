#include "MaterialSystem.h"

#include <Base/Material.h>
#include <RHI/Shader.h>
#include <RHI/RenderContext.h>
#include <algorithm>

NAMESPACE_START

ShaderHandle MaterialSystem::resolveShaderHandle(const MaterialAsset* materialAsset,
    const MaterialInstance* materialInstance, bool supportsNormalMapping) {
    ShaderHandle handle = materialAsset && materialAsset->shader.isValid()
        ? materialAsset->shader : ShaderHandle(ShaderLibrary::DefaultLitShaderName());
    const Material* material = materialInstance ? &materialInstance->material
        : (materialAsset ? &materialAsset->material : nullptr);
    // Variant selection uses the same resolved material as uniform binding.
    auto& defines = handle.defines;
    defines.erase(std::remove(defines.begin(), defines.end(), "MATERIAL_NORMAL_MAP"), defines.end());
    if (material && supportsNormalMapping && material->hasNormalMap())
        defines.emplace_back("MATERIAL_NORMAL_MAP");
    return handle;
}

static void bindMaterialTexture(RenderContext& context, const std::shared_ptr<Texture2D>& texture,
    Shader& shader, const char* uniformName, int& slot) {
    context.bindTexture2D(slot, Material::isSampledTexture(texture.get()) ? texture.get() : nullptr);
    shader.setInt(uniformName, slot++);
}

void MaterialSystem::bindMaterial(RenderContext& context, const Material& material, Shader& shader, int firstTextureSlot) {
    // MaterialSystem 是材质数据到 Shader uniform/texture 的唯一绑定入口。
    shader.use();
    shader.setVec3("ambientColor", material.ambientColor);
    shader.setVec3("diffuseColor", material.diffuseColor);
    shader.setVec3("specular", material.specularColor);
    shader.setVec3("specularColor", material.specularColor);
    shader.setVec3("emissiveColor", material.emissiveColor);
    shader.setFloat("metallic", material.metallic);
    shader.setFloat("roughness", material.roughness);
    shader.setFloat("shininess", material.shininess);
    shader.setFloat("opacity", material.opacity);
    shader.setInt("alphaMode", material.alphaMode == MaterialAlphaMode::Mask ? 1 : (material.isTransparent() ? 2 : 0));
    shader.setFloat("alphaCutoff", material.alphaCutoff);
    shader.setFloat("normalScale", material.normalScale);
    shader.setFloat("occlusionStrength", material.occlusionStrength);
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

    int slot = firstTextureSlot;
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
}

void MaterialSystem::bindMaterialAsset(RenderContext& context, const MaterialAsset* materialAsset, Shader& shader, int firstTextureSlot) {
    if (!materialAsset) {
        static Material defaultMaterial;
        bindMaterial(context, defaultMaterial, shader, firstTextureSlot);
        return;
    }
    bindMaterial(context, materialAsset->material, shader, firstTextureSlot);
}

void MaterialSystem::bindResolvedMaterial(RenderContext& context, const MaterialAsset* materialAsset, const MaterialInstance* materialInstance,
    Shader& shader, int firstTextureSlot) {
    // 实例数据优先；没有实例覆盖时继续使用共享 Asset，保持默认路径零额外复制。
    if (materialInstance) {
        bindMaterial(context, materialInstance->material, shader, firstTextureSlot);
        return;
    }
    bindMaterialAsset(context, materialAsset, shader, firstTextureSlot);
}

NAMESPACE_END
