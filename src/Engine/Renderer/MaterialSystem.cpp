#include "MaterialSystem.h"

#include <Base/Material.h>
#include <Base/Shader.h>
#include <Base/Texture2D.h>
#include <glad.h>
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

static bool bindTextureIfPresent(const std::shared_ptr<Texture2D>& texture, Shader& shader, const char* uniformName, int& slot, int* boundSlot = nullptr) {
    // 每种贴图固定占槽；缺图显式解绑。
    const bool valid = texture && texture->isValid();
    glActiveTexture(GL_TEXTURE0 + slot);
    glBindTexture(GL_TEXTURE_2D, valid ? texture->id : 0);
    shader.setInt(uniformName, slot);
    if (boundSlot) {
        *boundSlot = slot;
    }
    slot++;
    return valid;
}

void MaterialSystem::bindMaterial(const Material& material, Shader& shader, int firstTextureSlot) {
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
    int diffuseSlot = -1;
    bindTextureIfPresent(material.diffuseMap, shader, "diffuseMap", slot, &diffuseSlot);
    shader.setInt("baseTexture", diffuseSlot);
    bindTextureIfPresent(material.normalMap, shader, "normalMap", slot);
    bindTextureIfPresent(material.specularMap, shader, "specularMap", slot);
    bindTextureIfPresent(material.reflectionMap, shader, "reflectionMap", slot);
    bindTextureIfPresent(material.metallicMap, shader, "metallicMap", slot);
    bindTextureIfPresent(material.roughnessMap, shader, "roughnessMap", slot);
    bindTextureIfPresent(material.metallicRoughnessMap, shader, "metallicRoughnessMap", slot);
    bindTextureIfPresent(material.aoMap, shader, "aoMap", slot);
    bindTextureIfPresent(material.emissiveMap, shader, "emissiveMap", slot);
    bindTextureIfPresent(material.heightMap, shader, "heightMap", slot);
}

void MaterialSystem::bindMaterialAsset(const MaterialAsset* materialAsset, Shader& shader, int firstTextureSlot) {
    if (!materialAsset) {
        static Material defaultMaterial;
        bindMaterial(defaultMaterial, shader, firstTextureSlot);
        return;
    }
    bindMaterial(materialAsset->material, shader, firstTextureSlot);
}

void MaterialSystem::bindResolvedMaterial(const MaterialAsset* materialAsset, const MaterialInstance* materialInstance,
    Shader& shader, int firstTextureSlot) {
    // 实例数据优先；没有实例覆盖时继续使用共享 Asset，保持默认路径零额外复制。
    if (materialInstance) {
        bindMaterial(materialInstance->material, shader, firstTextureSlot);
        return;
    }
    bindMaterialAsset(materialAsset, shader, firstTextureSlot);
}

NAMESPACE_END
