#pragma once

#include <Base/Constants.h>
#include <memory>
#include <Assets/ShaderLibrary.h>

NAMESPACE_START

class Material;
class RenderContext;
struct MaterialAsset;
struct MaterialInstance;
class Shader;

class MaterialSystem {
public:
    // 同一图形阶段中连续使用相同程序和材质快照时，复用材质参数及贴图槽。
    class PassBindings {
    public:
        explicit PassBindings(float mipBias = 0.f) : mipBias_(mipBias) {}
        // 同一阶段使用同一个上下文和有效的着色器。只接受不可变快照，返回是否重新绑定。
        bool bind(RenderContext& context, const std::shared_ptr<const Material>& snapshot, Shader& shader);

    private:
        float mipBias_;
        std::shared_ptr<const Material> material_;
        const Shader* shader_ = nullptr;
    };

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
