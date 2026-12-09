#include "IBLSystem.h"
#include "FullscreenQuad.h"

#include <Assets/AssetManager.h>
#include <Base/Logger.h>
#include <RHI/Shader.h>
#include <glm/gtc/matrix_transform.hpp>

NAMESPACE_START

namespace {
const glm::mat4 kCaptureProjection = glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 10.0f);
const glm::mat4 kCaptureViews[] = {
    glm::lookAt(glm::vec3(0.0f), glm::vec3( 1.0f,  0.0f,  0.0f), glm::vec3(0.0f, -1.0f,  0.0f)),
    glm::lookAt(glm::vec3(0.0f), glm::vec3(-1.0f,  0.0f,  0.0f), glm::vec3(0.0f, -1.0f,  0.0f)),
    glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f,  1.0f,  0.0f), glm::vec3(0.0f,  0.0f,  1.0f)),
    glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f, -1.0f,  0.0f), glm::vec3(0.0f,  0.0f, -1.0f)),
    glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f,  0.0f,  1.0f), glm::vec3(0.0f, -1.0f,  0.0f)),
    glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f,  0.0f, -1.0f), glm::vec3(0.0f, -1.0f,  0.0f))
};

TextureDesc bakeTexture(const char* name, std::uint32_t size, TextureKind kind, TextureFormat format,
    MipmapMode mipmaps) {
    TextureDesc desc;
    desc.debugName = name;
    desc.width = size;
    desc.height = size;
    desc.kind = kind;
    desc.format = format;
    desc.usage = TextureUsage::Sampled | TextureUsage::ColorAttachment;
    desc.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    desc.sampler.mipmapMode = mipmaps;
    return desc;
}

bool drawCapture(RenderContext& context, GraphicsPipeline& pipeline, const Geometry& geometry,
    std::uint32_t vertices, Texture2D& target, std::uint32_t mip, std::uint32_t layer) {
    FrameBufferInfo frame;
    ColorAttachment color;
    color.texture = &target;
    color.subresource.mipLevel = mip;
    color.subresource.layer = layer;
    color.clearColor = glm::vec4(0.0f);
    frame.colorAttachments.push_back(color);
    if (!context.beginRendering(frame)) {
        Logger::Error("IBL capture attachment failed. texture=" + target.desc().debugName +
            ", mip=" + std::to_string(mip) + ", layer=" + std::to_string(layer));
        return false;
    }
    DepthStencilState depth;
    depth.depthTest = false;
    depth.depthWrite = false;
    context.setDepthStencilState(depth);
    context.bindPipeline(pipeline);
    context.draw(geometry, 0, vertices);
    context.endRendering();
    return context.checkErrors(target.desc().debugName.c_str());
}
} // namespace

IBLSystem::IBLSystem(RenderContext& context) : context_(context) {}
IBLSystem::~IBLSystem() = default;

bool IBLSystem::initialize(const std::string& hdrPath, AssetManager& assets) {
    if (initialized_) return true;
    Logger::Info("Initializing IBL. hdr=" + hdrPath);
    auto& shaders = assets.getShaderLibrary();
    const auto loadPass = [&](const char* name, const char* vertex, const char* fragment) {
        const std::string technique = std::string(ShaderLibrary::IBLShaderName()) + "/" + name;
        shaders.registerPass(technique, ShaderPassType::Forward, {vertex, fragment, ""});
        return shaders.getPassStrict(ShaderHandle(technique), ShaderPassType::Forward);
    };
    const char* cubeVertex = "resources/shaders/ibl_cubemap.vert";
    const auto equirectangular = loadPass("equirectangular", cubeVertex, "resources/shaders/ibl_equirectangular.frag");
    const auto irradiance = loadPass("irradiance", cubeVertex, "resources/shaders/ibl_irradiance.frag");
    const auto prefilter = loadPass("prefilter", cubeVertex, "resources/shaders/ibl_prefilter.frag");
    const auto brdf = loadPass("brdf-lut", "resources/shaders/ibl_brdf.vert", "resources/shaders/ibl_brdf.frag");
    needsShaders_ = !equirectangular || !irradiance || !prefilter || !brdf;
    if (needsShaders_) return false;

    const auto hdr = assets.loadEnvironmentTexture(hdrPath);
    if (!hdr) return false;
    const auto cube = createCubeGeometry();
    const auto quad = createFullscreenQuad(context_);
    if (!cube || !quad) return false;

    auto environmentMap = context_.createTexture(bakeTexture("ibl/environment", 512,
        TextureKind::Cube, TextureFormat::RGBA16_Float, MipmapMode::Linear));
    auto irradianceMap = context_.createTexture(bakeTexture("ibl/irradiance", 32,
        TextureKind::Cube, TextureFormat::RGBA16_Float, MipmapMode::None));
    constexpr std::uint32_t prefilterLevels = 5;
    auto prefilterDesc = bakeTexture("ibl/prefilter", 128,
        TextureKind::Cube, TextureFormat::RGBA16_Float, MipmapMode::Linear);
    prefilterDesc.mipLevels = prefilterLevels;
    auto prefilterMap = context_.createTexture(prefilterDesc);
    auto brdfLUT = context_.createTexture(bakeTexture("ibl/brdf", 512,
        TextureKind::TwoD, TextureFormat::RG16_Float, MipmapMode::None));
    if (!environmentMap || !irradianceMap || !prefilterMap || !brdfLUT) return false;

    GraphicsPipeline pipeline;
    pipeline.rasterizationState.cullMode = CullMode::None;
    const auto captureFaces = [&](Shader& shader, Texture2D& target, std::uint32_t mip) {
        pipeline.shader = &shader;
        shader.use();
        shader.setMat4("projection", kCaptureProjection);
        for (std::uint32_t face = 0; face < 6; ++face) {
            shader.setMat4("view", kCaptureViews[face]);
            if (!drawCapture(context_, pipeline, *cube, 36, target, mip, face)) return false;
        }
        return true;
    };

    equirectangular->use();
    equirectangular->setInt("equirectangularMap", 0);
    context_.bindTexture2D(0, hdr.get());
    if (!captureFaces(*equirectangular, *environmentMap, 0) || !context_.generateMipmaps(*environmentMap)) return false;

    irradiance->use();
    irradiance->setInt("environmentMap", 0);
    context_.bindTexture(0, environmentMap.get(), TextureKind::Cube);
    if (!captureFaces(*irradiance, *irradianceMap, 0)) return false;

    prefilter->use();
    prefilter->setInt("environmentMap", 0);
    for (std::uint32_t mip = 0; mip < prefilterLevels; ++mip) {
        prefilter->setFloat("roughness", static_cast<float>(mip) / (prefilterLevels - 1));
        if (!captureFaces(*prefilter, *prefilterMap, mip)) return false;
    }

    pipeline.shader = brdf.get();
    if (!drawCapture(context_, pipeline, *quad, 6, *brdfLUT, 0, 0)) return false;

    irradianceMap_ = std::move(irradianceMap);
    prefilterMap_ = std::move(prefilterMap);
    brdfLUTTexture_ = std::move(brdfLUT);
    initialized_ = true;
    Logger::Info("IBL initialized. hdr=" + hdrPath);
    return true;
}

void IBLSystem::bindToShader(RenderContext& context, const Shader& shader, const IBLSystem* environment) {
    constexpr int irradianceSlot = 12;
    constexpr int prefilterSlot = 13;
    constexpr int brdfLutSlot = 14;
    const bool enabled = environment && environment->initialized_;
    shader.use();
    shader.setBool("hasIBL", enabled);
    shader.setFloat("iblIntensity", enabled ? 1.0f : 0.0f);
    shader.setInt("irradianceMap", irradianceSlot);
    shader.setInt("prefilterMap", prefilterSlot);
    shader.setInt("brdfLUT", brdfLutSlot);
    context.bindTexture(irradianceSlot, enabled ? environment->irradianceMap_.get() : nullptr, TextureKind::Cube);
    context.bindTexture(prefilterSlot, enabled ? environment->prefilterMap_.get() : nullptr, TextureKind::Cube);
    context.bindTexture2D(brdfLutSlot, enabled ? environment->brdfLUTTexture_.get() : nullptr);
}

std::unique_ptr<Geometry> IBLSystem::createCubeGeometry() {
    const float vertices[] = {
        -1.0f,-1.0f,-1.0f,  1.0f, 1.0f,-1.0f,  1.0f,-1.0f,-1.0f,
         1.0f, 1.0f,-1.0f, -1.0f,-1.0f,-1.0f, -1.0f, 1.0f,-1.0f,
        -1.0f,-1.0f, 1.0f,  1.0f,-1.0f, 1.0f,  1.0f, 1.0f, 1.0f,
         1.0f, 1.0f, 1.0f, -1.0f, 1.0f, 1.0f, -1.0f,-1.0f, 1.0f,
        -1.0f, 1.0f, 1.0f, -1.0f, 1.0f,-1.0f, -1.0f,-1.0f,-1.0f,
        -1.0f,-1.0f,-1.0f, -1.0f,-1.0f, 1.0f, -1.0f, 1.0f, 1.0f,
         1.0f, 1.0f, 1.0f,  1.0f,-1.0f,-1.0f,  1.0f, 1.0f,-1.0f,
         1.0f,-1.0f,-1.0f,  1.0f, 1.0f, 1.0f,  1.0f,-1.0f, 1.0f,
        -1.0f,-1.0f,-1.0f,  1.0f,-1.0f,-1.0f,  1.0f,-1.0f, 1.0f,
         1.0f,-1.0f, 1.0f, -1.0f,-1.0f, 1.0f, -1.0f,-1.0f,-1.0f,
        -1.0f, 1.0f,-1.0f,  1.0f, 1.0f, 1.0f,  1.0f, 1.0f,-1.0f,
         1.0f, 1.0f, 1.0f, -1.0f, 1.0f,-1.0f, -1.0f, 1.0f, 1.0f
    };


    GeometryDesc desc;
    desc.vertexCount = 36;
    desc.layout.strideBytes = 3 * sizeof(float);
    desc.layout.attributes = {{0, 3, 0}};
    return context_.createGeometry(desc, vertices);
}

NAMESPACE_END
