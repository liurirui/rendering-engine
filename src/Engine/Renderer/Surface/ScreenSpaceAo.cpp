#include "ScreenSpaceAo.h"

#include <Assets/ShaderLibrary.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <RHI/Shader.h>
#include <glm/glm.hpp>
#include <stdexcept>

NAMESPACE_START

static RenderGraphResourceHandle addAoPass(RenderGraph& graph, const Geometry& quad, std::shared_ptr<Shader> shader,
    const char* name, SceneNormalRoughnessOutput surface, glm::ivec2 extent, const CameraView& view,
    float radius, float strength, RenderGraphResourceHandle half = {}) {
    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = extent.x;
    desc.height = extent.y;
    auto& color = desc.colors.emplace_back();
    color.format = TextureFormat::R8_UNorm;
    color.clearColor = glm::vec4(1.f);
    color.sampler.minFilter = color.sampler.magFilter = TexelFilter::Nearest;
    color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    const auto output = graph.createTransientFramebuffer(name, desc);
    const auto destination = output.colors.front();
    std::vector<RenderGraphResourceAccess> resources{
        {surface.depth, TextureAccess::ShaderSample}, {surface.normalRoughness, TextureAccess::ShaderSample},
        {destination, TextureAccess::ColorAttachment}};
    if (half.isValid()) resources.emplace_back(half, TextureAccess::ShaderSample);

    graph.addPass(name, std::move(resources), [&graph, &quad, shader = std::move(shader), output, surface, view,
        half, radius, strength, name](RenderContext* context, const RenderGraphPassInputs& inputs) {
        auto* target = graph.framebufferTarget(output.framebuffer);
        if (!target || !context->beginRendering(target->framebuffer())) return RenderGraphPassResult::Skipped;
        const bool drawn = runRenderCommand(name, [&] {
            context->setDepthStencilState({false, false});
            GraphicsPipeline pipeline;
            pipeline.shader = shader.get();
            pipeline.rasterizationState.cullMode = CullMode::None;
            context->bindPipeline(pipeline);
            const auto bind = [&](int slot, const char* uniform, RenderGraphResourceHandle handle) {
                const auto* texture = inputs.sampledTexture(handle);
                if (!texture || !context->bindPassTexture2D(slot, *texture))
                    throw std::runtime_error("Screen-space AO could not bind its input texture.");
                shader->setInt(uniform, slot);
            };
            bind(0, "sceneDepth", surface.depth);
            bind(1, "normalRoughness", surface.normalRoughness);
            if (half.isValid()) bind(2, "halfOcclusion", half);
            shader->setMat4("projection", view.projection);
            shader->setMat4("inverseProjection", glm::inverse(view.projection));
            shader->setMat4("view", view.view);
            shader->setFloat("radius", radius);
            shader->setFloat("strength", strength);
            context->draw(quad, 0, 6);
        });
        const bool ended = runRenderCommand(name, [&] { context->endRendering(); });
        return context->checkErrors(name) && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
    });
    return destination;
}

ScreenSpaceAoOutput addScreenSpaceAoPasses(RenderGraph& graph, ShaderLibrary& shaders, const Geometry& quad,
    SceneNormalRoughnessOutput surface, glm::ivec2 extent, const CameraView& view, const ScreenSpaceAoOptions& options) {
    if (!surface.depth.isValid()) return {};
    const char* ssao = ShaderLibrary::ScreenSpaceAoShaderName();
    auto upsampleShader = shaders.getPassStrict(ShaderHandle(ssao, {"ENGINE_AO_BILATERAL"}), ShaderPassType::Forward);
    if (!upsampleShader) return {};
    auto halfShader = options.algorithm == ScreenSpaceAoAlgorithm::Gtao
        ? shaders.getPassStrict(ShaderHandle(ShaderLibrary::GtaoShaderName()), ShaderPassType::Forward) : nullptr;
    const auto algorithm = halfShader ? ScreenSpaceAoAlgorithm::Gtao : ScreenSpaceAoAlgorithm::Ssao;
    if (!halfShader) halfShader = shaders.getPassStrict(ShaderHandle(ssao), ShaderPassType::Forward);
    if (!halfShader) return {};

    const float radius = std::clamp(options.radius, .01f, 12.f);
    const float strength = std::clamp(options.strength, 0.f, 4.f);
    const glm::ivec2 halfExtent = (extent + 1) / 2;
    const auto half = addAoPass(graph, quad, std::move(halfShader), algorithm == ScreenSpaceAoAlgorithm::Gtao ? "scene/gtao-half" : "scene/ssao-half",
        surface, halfExtent, view, radius, strength);
    const auto full = addAoPass(graph, quad, std::move(upsampleShader), "scene/ssao-bilateral", surface, extent, view, radius, strength, half);
    return {half, full, algorithm};
}

NAMESPACE_END
