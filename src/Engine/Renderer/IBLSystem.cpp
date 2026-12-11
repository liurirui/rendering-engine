#include "IBLSystem.h"
#include "FullscreenQuad.h"
#include "RenderCommand.h"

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
    bool began = false;
    if (!runRenderCommand("IBL capture begin", [&] { began = context.beginRendering(frame); }) || !began) {
        Logger::Error("IBL capture attachment failed. texture=" + target.desc().debugName +
            ", mip=" + std::to_string(mip) + ", layer=" + std::to_string(layer));
        return false;
    }
    const bool drawn = runRenderCommand("IBL capture draw", [&] {
        DepthStencilState depth;
        depth.depthTest = false;
        depth.depthWrite = false;
        context.setDepthStencilState(depth);
        context.bindPipeline(pipeline);
        context.draw(geometry, 0, vertices);
    });
    // 绘制拒绝时也结束已开启的阶段，后续场景仍需要同一个命令上下文。
    const bool ended = runRenderCommand("IBL capture end", [&] { context.endRendering(); });
    return context.checkErrors(target.desc().debugName.c_str()) && drawn && ended;
}
} // 匿名命名空间结束

IBLSystem::IBLSystem(RenderContext& context) : context_(context) {}
IBLSystem::~IBLSystem() = default;

bool IBLSystem::initialize(const std::string& hdrPath, AssetManager& assets) {
    initialized_ = false;
    needsShaders_ = false;
    environmentMaps_ = {};
    brdfLUTTexture_.reset();
    const auto source = assets.readEnvironmentSource(hdrPath);
    if (!source.bytes || source.decodeRejected) return false;

    auto& shaders = assets.getShaderLibrary();
    const auto loadPass = [&](const char* name) {
        return shaders.getPassStrict(ShaderHandle(std::string(ShaderLibrary::IBLShaderName()) + "/" + name), ShaderPassType::Forward);
    };
    const std::array programs{loadPass("equirectangular"), loadPass("irradiance"), loadPass("prefilter")};
    const auto brdf = loadPass("brdf-lut");
    needsShaders_ = !programs[0] || !programs[1] || !programs[2] || !brdf;
    if (needsShaders_) return false;

    IBLEnvironmentKey environment;
    environment.hdr = source.bytes;
    environment.sourceSampler.addressMode = SamplerAddressMode::ClampToEdge;
    environment.textures = {
        bakeTexture("ibl/environment", 512, TextureKind::Cube, TextureFormat::RGBA16_Float, MipmapMode::Linear),
        bakeTexture("ibl/irradiance", 32, TextureKind::Cube, TextureFormat::RGBA16_Float, MipmapMode::None),
        bakeTexture("ibl/prefilter", 128, TextureKind::Cube, TextureFormat::RGBA16_Float, MipmapMode::Linear)};
    environment.textures[2].mipLevels = 5;
    for (std::size_t index = 0; index < programs.size(); ++index)
        environment.programs[index] = {programs[index], programs[index]->programRevision()};
    IBLBrdfKey integration{bakeTexture("ibl/brdf", 512, TextureKind::TwoD, TextureFormat::RG16_Float, MipmapMode::None),
        {brdf, brdf->programRevision()}};

    auto& cache = assets.iblCache();
    const auto recording = context_.recordingSubmission();
    auto maps = cache.findEnvironment(environment, recording);
    if (!maps.irradiance) {
        const bool baked = runRenderCommand("IBL environment bake", [&] {
            if (const auto hdr = assets.loadEnvironmentTexture(source, environment.sourceSampler))
                maps = bakeEnvironment(*hdr, environment.textures, programs);
        });
        if (!baked || !maps.irradiance || !maps.prefilter) return false;
        cache.storeEnvironment(std::move(environment), maps, recording);
        Logger::Info("IBL environment baked. hdr=" + source.path);
    }
    auto lut = cache.findBrdf(integration, recording);
    if (!lut) {
        const bool baked = runRenderCommand("IBL BRDF integration", [&] { lut = bakeBrdf(integration.texture, *brdf); });
        if (!baked || !lut) return false;
        cache.storeBrdf(std::move(integration), lut, recording);
        Logger::Info("IBL BRDF LUT baked.");
    }
    environmentMaps_ = std::move(maps);
    brdfLUTTexture_ = std::move(lut);
    initialized_ = true;
    return true;
}

IBLEnvironmentMaps IBLSystem::bakeEnvironment(const Texture2D& hdr, const std::array<TextureDesc, 3>& textures,
    const std::array<std::shared_ptr<Shader>, 3>& programs) {
    const auto& [equirectangular, irradiance, prefilter] = programs;
    const auto cube = createCubeGeometry();
    if (!cube) return {};
    auto environmentMap = context_.createTexture(textures[0]);
    auto irradianceMap = context_.createTexture(textures[1]);
    auto prefilterMap = context_.createTexture(textures[2]);
    if (!environmentMap || !irradianceMap || !prefilterMap) return {};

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

    const auto captureWithInput = [&](const Texture2D& source, const auto& capture) {
        const auto kind = source.desc().kind;
        bool captured = false;
        const bool ran = runRenderCommand("IBL capture input", [&] {
            context_.bindTexture(0, &source, kind);
            captured = capture();
        });
        const bool unbound = runRenderCommand("IBL capture input release", [&] { context_.bindTexture(0, nullptr, kind); });
        return ran && captured && unbound;
    };
    const bool converted = captureWithInput(hdr, [&] {
        equirectangular->use();
        equirectangular->setInt("equirectangularMap", 0);
        return captureFaces(*equirectangular, *environmentMap, 0);
    });
    if (!converted || !context_.generateMipmaps(*environmentMap)) return {};

    const bool filtered = captureWithInput(*environmentMap, [&] {
        irradiance->use();
        irradiance->setInt("environmentMap", 0);
        if (!captureFaces(*irradiance, *irradianceMap, 0)) return false;

        prefilter->use();
        prefilter->setInt("environmentMap", 0);
        const auto prefilterLevels = textures[2].mipLevels;
        for (std::uint32_t mip = 0; mip < prefilterLevels; ++mip) {
            prefilter->setFloat("roughness", static_cast<float>(mip) / (prefilterLevels - 1));
            if (!captureFaces(*prefilter, *prefilterMap, mip)) return false;
        }
        return true;
    });
    if (!filtered) return {};
    return {std::move(irradianceMap), std::move(prefilterMap)};
}

std::shared_ptr<const Texture2D> IBLSystem::bakeBrdf(const TextureDesc& texture, Shader& shader) {
    const auto quad = createFullscreenQuad(context_);
    auto lut = context_.createTexture(texture);
    if (!quad || !lut) return {};
    GraphicsPipeline pipeline;
    pipeline.rasterizationState.cullMode = CullMode::None;
    pipeline.shader = &shader;
    if (!drawCapture(context_, pipeline, *quad, 6, *lut, 0, 0)) return {};
    return std::shared_ptr<const Texture2D>(std::move(lut));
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
    context.bindTexture(irradianceSlot, enabled ? environment->environmentMaps_.irradiance.get() : nullptr, TextureKind::Cube);
    context.bindTexture(prefilterSlot, enabled ? environment->environmentMaps_.prefilter.get() : nullptr, TextureKind::Cube);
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
