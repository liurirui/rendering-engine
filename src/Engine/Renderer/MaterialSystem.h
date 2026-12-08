#pragma once

#include <Base/Constants.h>
#include <Base/ShaderLibrary.h>

NAMESPACE_START

class Material;
struct MaterialAsset;
struct MaterialInstance;
class Shader;

class MaterialSystem {
public:
    static ShaderHandle resolveShaderHandle(const MaterialAsset* materialAsset,
        const MaterialInstance* materialInstance, bool supportsNormalMapping);
    static void bindMaterial(const Material& material, Shader& shader, int firstTextureSlot = 2);
    static void bindMaterialAsset(const MaterialAsset* materialAsset, Shader& shader, int firstTextureSlot = 2);
    static void bindResolvedMaterial(const MaterialAsset* materialAsset, const MaterialInstance* materialInstance,
        Shader& shader, int firstTextureSlot = 2);
};

NAMESPACE_END
