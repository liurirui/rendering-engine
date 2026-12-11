#include "SceneTransmission.h"

#include <Assets/ShaderLibrary.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <RHI/Shader.h>
#include <stdexcept>

NAMESPACE_START

RenderGraphResourceHandle addTransmissionInput(RenderGraph& graph, ShaderLibrary& shaders, const Geometry& quad,
    RenderGraphResourceHandle opaqueColor, RenderGraphResourceHandle opaqueDepth, const CameraView& view) {
    const auto source = graph.textureDescription(opaqueColor);
    const auto depth = graph.textureDescription(opaqueDepth);
    if (!source || !depth || source->samples != 1 || depth->samples != 1 ||
        source->width != depth->width || source->height != depth->height) return {};
    const auto shader = shaders.getPassStrict(
        ShaderHandle(ShaderLibrary::SceneTransmissionInputShaderName(), {"ENGINE_TRANSMISSION_BACKGROUND"}), ShaderPassType::Forward);
    if (!shader) return {};
    constexpr auto name = "scene/transmission-input";
    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = source->width;
    desc.height = source->height;
    auto& color = desc.colors.emplace_back();
    color.sampler.minFilter = color.sampler.magFilter = TexelFilter::Nearest;
    color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    const auto output = graph.createTransientFramebuffer(name, desc);
    const auto targetColor = output.colors.front();
    using Access = RenderGraphResourceAccess;
    graph.addPass(name, {Access::sampleIfWritten(opaqueColor), Access::sampleIfWritten(opaqueDepth),
        {targetColor, TextureAccess::ColorAttachment}},
        [&graph, &quad, shader, opaqueColor, opaqueDepth, framebuffer = output.framebuffer,
            inverseProjection = glm::inverse(view.projection), name](RenderContext* context, const RenderGraphPassInputs& inputs) {
            const auto* scene = inputs.sampledTexture(opaqueColor);
            const auto* depth = inputs.sampledTexture(opaqueDepth);
            auto* target = graph.framebufferTarget(framebuffer);
            if (!scene || !depth || !target || !context->beginRendering(target->framebuffer())) return RenderGraphPassResult::Skipped;
            const bool drawn = runRenderCommand(name, [&] {
                context->setDepthStencilState({false, false});
                GraphicsPipeline pipeline;
                pipeline.shader = shader.get();
                pipeline.rasterizationState.cullMode = CullMode::None;
                context->bindPipeline(pipeline);
                if (!context->bindPassTexture2D(0, *depth) || !context->bindPassTexture2D(1, *scene))
                    throw std::runtime_error("Transmission background could not bind opaque inputs.");
                shader->setInt("sceneDepth", 0);
                shader->setInt("sceneColor", 1);
                shader->setMat4("inverseProjection", inverseProjection);
                context->draw(quad, 0, 6);
            });
            const bool ended = runRenderCommand(name, [&] { context->endRendering(); });
            return context->checkErrors(name) && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    return targetColor;
}

NAMESPACE_END
