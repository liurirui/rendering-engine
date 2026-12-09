#pragma once

#include <Base/Constants.h>
#include <Assets/ShaderLibrary.h>

NAMESPACE_START

class Material;
class RenderContext;
struct MaterialAsset;
struct MaterialInstance;
class Shader;

class MaterialSystem {
public:
    static ShaderHandle resolveShaderHandle(const MaterialAsset* materialAsset,
        const MaterialInstance* materialInstance, bool supportsNormalMapping);
    static void bindMaterial(RenderContext& context, const Material& material, Shader& shader, int firstTextureSlot = 2);
    static void bindMaterialAsset(RenderContext& context, const MaterialAsset* materialAsset, Shader& shader, int firstTextureSlot = 2);
    static void bindResolvedMaterial(RenderContext& context, const MaterialAsset* materialAsset, const MaterialInstance* materialInstance,
        Shader& shader, int firstTextureSlot = 2);
};

NAMESPACE_END
