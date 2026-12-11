#include "WeightedTransparency.h"

#include <Assets/ShaderLibrary.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <RHI/Shader.h>
#include <stdexcept>

NAMESPACE_START

void addWeightedTransparency(RenderGraph& graph, ShaderLibrary& shaders, const Geometry& quad,
    RenderGraphResourceHandle sceneColor, RenderGraphResourceHandle bloomMask, RenderGraphResourceHandle sceneDepth,
    FrameBufferInfo& sceneLoadTarget, std::vector<RenderGraphResourceAccess> lighting,
    DrawWeightedTransparency draw, std::function<void()> applied) {
    const auto shader = shaders.getPassStrict(
        ShaderHandle(ShaderLibrary::WeightedTransparencyCompositeShaderName()), ShaderPassType::Forward);
    const auto scene = graph.textureDescription(sceneColor);
    if (!shader || !scene || scene->samples != 1) return;

    constexpr auto accumulationName = "scene/weighted-accumulation";
    RenderTargetDesc desc;
    desc.debugName = accumulationName;
    desc.width = scene->width;
    desc.height = scene->height;
    desc.colors.resize(2);
    for (auto& color : desc.colors) {
        color.sampler.minFilter = color.sampler.magFilter = TexelFilter::Nearest;
        color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    }
    const auto accum = graph.createTransientFramebuffer(accumulationName, desc);
    const auto depthAccess = RenderGraphResourceAccess::depthAttachment(sceneDepth, sceneLoadTarget.depthStencilAttachment,
        DepthAttachmentUse::TestOnly);
    lighting.emplace_back(accum.colors[0], TextureAccess::ColorAttachment);
    lighting.emplace_back(accum.colors[1], TextureAccess::ColorAttachment);
    lighting.push_back(depthAccess);
    graph.addPass(accumulationName, std::move(lighting),
        [&graph, framebuffer = accum.framebuffer, depth = sceneLoadTarget.depthStencilAttachment,
            draw = std::move(draw)](RenderContext* context, const RenderGraphPassInputs& inputs) {
            auto* target = graph.framebufferTarget(framebuffer);
            if (!target) return RenderGraphPassResult::Skipped;
            FrameBufferInfo depthTestTarget;
            depthTestTarget.colorAttachments = target->framebuffer().colorAttachments;
            depthTestTarget.depthStencilAttachment = depth;
            return draw(context, inputs, depthTestTarget);
        });

    constexpr auto compositeName = "scene/weighted-composite";
    using Access = RenderGraphResourceAccess;
    graph.addPass(compositeName, {Access::sampleIfWritten(accum.colors[0]), Access::sampleIfWritten(accum.colors[1]),
        Access::colorAttachment(sceneColor, sceneLoadTarget.colorAttachments[0]),
        Access::colorAttachment(bloomMask, sceneLoadTarget.colorAttachments[1]), depthAccess},
        [&quad, shader, weightedColor = accum.colors[0], weightedEmission = accum.colors[1], &sceneLoadTarget,
            applied = std::move(applied), compositeName](RenderContext* context, const RenderGraphPassInputs& inputs) {
            const auto* color = inputs.sampledTexture(weightedColor);
            const auto* emission = inputs.sampledTexture(weightedEmission);
            if (!color || !emission || !context->beginRendering(sceneLoadTarget)) return RenderGraphPassResult::Skipped;
            const bool drawn = runRenderCommand(compositeName, [&] {
                context->setDepthStencilState({false, false});
                GraphicsPipeline pipeline;
                pipeline.shader = shader.get();
                pipeline.rasterizationState.cullMode = CullMode::None;
                BlendState over;
                over.enabled = true;
                over.srcColor = BlendFactor::SrcAlpha;
                pipeline.rasterizationState.blendState.attachmentsBlendState = {{0, over}, {1, over}};
                context->bindPipeline(pipeline);
                if (!context->bindPassTexture2D(0, *color) || !context->bindPassTexture2D(1, *emission))
                    throw std::runtime_error("Could not bind weighted transparency accumulations.");
                shader->setInt("weightedColor", 0);
                shader->setInt("weightedEmission", 1);
                context->draw(quad, 0, 6);
            });
            const bool ended = runRenderCommand(compositeName, [&] { context->endRendering(); });
            if (!context->checkErrors(compositeName) || !ended) return RenderGraphPassResult::Failed;
            // 阶段载入原附件。尚未发出绘制的失败仍可沿用完整的有序透明队列。
            if (!drawn) return RenderGraphPassResult::Skipped;
            applied();
            return RenderGraphPassResult::Success;
        });
}

NAMESPACE_END
