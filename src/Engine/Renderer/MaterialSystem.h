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
    static ShaderHandle resolveShaderHandle(const MaterialAsset* materialAsset,
        const Material& material, bool supportsNormalMapping);
    // mipBias 以 mip 层为单位，仅影响支持该采样参数的材质纹理。
    static void bindMaterial(RenderContext& context, const Material& material, Shader& shader, int firstTextureSlot = 2, float mipBias = 0.f);
    static void bindMaterialAsset(RenderContext& context, const MaterialAsset* materialAsset, Shader& shader, int firstTextureSlot = 2);
    static void bindResolvedMaterial(RenderContext& context, const MaterialAsset* materialAsset, const MaterialInstance* materialInstance,
        Shader& shader, int firstTextureSlot = 2, float mipBias = 0.f);
};

NAMESPACE_END
