#include "SceneHistory.h"
#include <Assets/ShaderLibrary.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/FullscreenQuad.h>
#include <RHI/Shader.h>

NAMESPACE_START

RenderGraphExportHandle SceneHistoryCapture::addPass(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
    SceneHistoryTargets& history, RenderGraphResourceHandle color, RenderGraphResourceHandle depth,
    glm::ivec2 extent, glm::vec2 jitterPixels, const glm::mat4& projection) {
    auto shader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::SceneHistoryShaderName()), ShaderPassType::Forward);
    if (!shader) return {};
    if (!quad_) quad_ = createFullscreenQuad(context);
    if (!quad_) return {};

    auto& writeTarget = history.targets[history.writeIndex];
    if (!writeTarget) {
        RenderTargetDesc desc;
        desc.debugName = "temporal/scene-history";
        desc.width = extent.x;
        desc.height = extent.y;
        auto& attachment = desc.colors.emplace_back();
        attachment.format = TextureFormat::RGBA32_Float;
        attachment.sampler.addressMode = SamplerAddressMode::ClampToEdge;
        auto target = std::make_unique<RenderTarget>(context, desc);
        if (!target->isValid()) return {};
        writeTarget = std::move(target);
    }
    const auto output = graph.importTexture("temporal scene history", *writeTarget->colorTexture());
    graph.addPass("temporal scene history", {{color, TextureAccess::ShaderSample}, {depth, TextureAccess::ShaderSample},
        {output, TextureAccess::ColorAttachment}}, [shader, color, depth, target = writeTarget.get(), geometry = quad_.get(),
            jitterUV = jitterPixels / glm::vec2(extent), inverseProjection = glm::inverse(projection)]
            (RenderContext* context, const RenderGraphPassInputs& inputs) {
        if (!context->beginRendering(target->framebuffer())) return RenderGraphPassResult::Skipped;
        const bool drawn = runRenderCommand("Scene history draw failed", [&] {
            DepthStencilState state;
            state.depthTest = state.depthWrite = false;
            context->setDepthStencilState(state);
            GraphicsPipeline pipeline;
            pipeline.shader = shader.get();
            pipeline.rasterizationState.cullMode = CullMode::None;
            context->bindPipeline(pipeline);
            shader->setVec2("jitterUV", jitterUV.x, jitterUV.y);
            shader->setMat4("inverseProjection", inverseProjection);
            shader->setInt("sceneColor", 0);
            shader->setInt("sceneDepth", 1);
            context->bindTexture2D(0, inputs.sampledTexture(color));
            context->bindTexture2D(1, inputs.sampledTexture(depth));
            context->draw(*geometry, 0, 6);
        });
        const bool ended = runRenderCommand("Scene history end failed", [&] { context->endRendering(); });
        return context->checkErrors("scene history") && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
    });
    return graph.exportTexture("captured scene history", {output});
}

NAMESPACE_END
