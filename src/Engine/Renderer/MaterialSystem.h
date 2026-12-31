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
    // Coverage 只供已核验仅依赖透明度裁剪的程序使用。
    enum class Inputs { Full, Coverage };
    // 同一图形阶段中复用材质绑定。外部若改写材质参数或纹理槽，须先重置该对象。
    class PassBindings {
    public:
        explicit PassBindings(float mipBias = 0.f) : mipBias_(mipBias) {}
        // 同一阶段使用同一个上下文和有效的着色器。只接受不可变快照，返回是否重新绑定。
        bool bind(RenderContext& context, const std::shared_ptr<const Material>& snapshot, Shader& shader,
            Inputs inputs = Inputs::Full);

    private:
        float mipBias_;
        Inputs inputs_ = Inputs::Full;
        std::shared_ptr<const Material> material_;
        const Shader* shader_ = nullptr;
    };

    static ShaderHandle resolveShaderHandle(const MaterialAsset* materialAsset,
        const MaterialInstance* materialInstance, bool supportsNormalMapping);
    static ShaderHandle resolveShaderHandle(const MaterialAsset* materialAsset,
        const Material& material, bool supportsNormalMapping);
    // MATERIAL_NO_SURFACE_LIGHTING 只豁免 AO 和局部灯表，不改变网格的深度与排序。
    static bool usesSurfaceLighting(const ShaderHandle& handle);
    // MATERIAL_VIEW_ENVIRONMENT 在程序切换时接收时间（秒）和云量 [0,1]。
    static void bindEnvironment(Shader& shader, const ShaderHandle& handle, float timeSeconds, float overcast);
    // mipBias 以 mip 层为单位，仅影响支持该采样参数的材质纹理。
    static void bindMaterial(RenderContext& context, const Material& material, Shader& shader, int firstTextureSlot = 2, float mipBias = 0.f);
    static void bindMaterialAsset(RenderContext& context, const MaterialAsset* materialAsset, Shader& shader, int firstTextureSlot = 2);
    static void bindResolvedMaterial(RenderContext& context, const MaterialAsset* materialAsset, const MaterialInstance* materialInstance,
        Shader& shader, int firstTextureSlot = 2, float mipBias = 0.f);
};

NAMESPACE_END
