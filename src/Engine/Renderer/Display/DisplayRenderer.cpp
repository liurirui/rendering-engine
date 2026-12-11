#include "DisplayRenderer.h"
#include <Assets/ShaderLibrary.h>
#include <Renderer/FullscreenQuad.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RenderFrameOptions.h>
#include <RHI/Shader.h>
#include <array>

namespace realtimerenderingengine {

DisplayRenderer::DisplayRenderer(RenderContext& context, ShaderLibrary& shaders)
    : context_(context), shaders_(shaders) {}

DisplayRenderer::~DisplayRenderer() = default;

FrameColorCandidates DisplayRenderer::render(RenderGraph& graph, const FrameColorCandidates& hdr,
    int width, int height, const DisplayOptions& options) {
    if (!options.enabled || hdr.empty() || !hdr.front().isValid()) return {};
    if (!quad_) quad_ = createFullscreenQuad(context_);
    if (!quad_) return {};

    const float exposure = options.effectiveExposure();
    const auto toneMap = addPass(graph, hdr, width, height, "display/tone-map", ShaderLibrary::ToneMapShaderName(),
        [exposure](Shader& shader, const Texture2D&, const RenderGraphPassInputs&) { shader.setFloat("exposure", exposure); });
    if (!toneMap.isValid()) return {};

    FrameColorCandidates outputs{toneMap};
    if (options.antiAliasing == DisplayAntiAliasing::FXAA) {
        const auto fxaa = addPass(graph, {toneMap}, width, height, "display/fxaa", ShaderLibrary::FxaaShaderName(),
            [quality = options.fxaaQuality](Shader& shader, const Texture2D& input, const RenderGraphPassInputs&) {
                shader.setVec2("pixelSize", 1.0f / input.width(), 1.0f / input.height());
                shader.setInt("fxaaLowQuality", quality == FxaaQuality::Low ? 1 : 0);
            });
        if (fxaa.isValid()) outputs.push_back(fxaa);
    }
    return outputs;
}

RenderGraphResourceHandle DisplayRenderer::addPass(RenderGraph& graph, const FrameColorCandidates& inputs,
    int width, int height, const char* name, const char* technique,
    const std::function<void(Shader&, const Texture2D&, const RenderGraphPassInputs&)>& setParameters,
    const FrameColorCandidates& extraSamples) {
    const auto shader = shaders_.getPassStrict(ShaderHandle(technique), ShaderPassType::Forward);
    if (!shader) return {};

    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = width;
    desc.height = height;
    RenderTargetColorDesc color;
    color.format = TextureFormat::RGBA16_Float;
    color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    desc.colors.push_back(color);
    const auto output = graph.createTransientFramebuffer(name, desc);
    std::vector<RenderGraphResourceAccess> resources;
    for (const auto candidate : inputs) resources.push_back(RenderGraphResourceAccess::sampleIfWritten(candidate));
    for (const auto sample : extraSamples) resources.push_back(RenderGraphResourceAccess::sampleIfWritten(sample));
    resources.emplace_back(output.colors.front(), TextureAccess::ColorAttachment);

    graph.addPass(name, std::move(resources),
        [this, &graph, inputs, framebuffer = output.framebuffer, shader, name, setParameters](RenderContext* context,
            const RenderGraphPassInputs& passInputs) {
            const auto* input = resolveSampledFrameColor(passInputs, inputs);
            auto* target = graph.framebufferTarget(framebuffer);
            if (!input || !target || !context->beginRendering(target->framebuffer())) return RenderGraphPassResult::Skipped;
            const bool drawn = runRenderCommand(name, [&] {
                DepthStencilState depth;
                depth.depthTest = depth.depthWrite = false;
                context->setDepthStencilState(depth);
                GraphicsPipeline pipeline;
                pipeline.shader = shader.get();
                pipeline.rasterizationState.cullMode = CullMode::None;
                context->bindPipeline(pipeline);
                shader->setInt("screenTexture", 0);
                context->bindTexture2D(0, input);
                setParameters(*shader, *input, passInputs);
                context->draw(*quad_, 0, 6);
            });
            const bool ended = runRenderCommand(name, [&] { context->endRendering(); });
            return context->checkErrors(name) && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    return output.colors.front();
}

RenderGraphResourceHandle DisplayRenderer::addTemporalDebug(RenderGraph& graph, TemporalDebugView mode, const TemporalDebugInputs& inputs,
    glm::ivec2 extent, glm::vec2 jitterPixels, float exposure, bool hasPrevious) {
    if (!quad_ || !inputs.scene.isValid()) return {};
    std::array<RenderGraphResourceHandle, 4> sources{};
    switch (mode) {
    case TemporalDebugView::Jitter: sources[0] = inputs.scene; break;
    case TemporalDebugView::Velocity: sources[0] = inputs.motion; break;
    case TemporalDebugView::Reprojection: sources[0] = inputs.reprojected; break;
    case TemporalDebugView::Rejection: sources = {inputs.current, inputs.motion, inputs.reprojected, inputs.validated}; break;
    case TemporalDebugView::ClipDifference: sources = {inputs.validated, inputs.clipped}; break;
    case TemporalDebugView::Weight: sources[0] = inputs.feedback; break;
    default: return {};
    }
    FrameColorCandidates extra;
    for (const auto source : sources) if (source.isValid() && source != inputs.scene) extra.push_back(source);
    return addPass(graph, {inputs.scene}, extent.x, extent.y, "display/temporal-debug", ShaderLibrary::TemporalDebugShaderName(),
        [this, sources, mode, hasPrevious, exposure, jitterUV = jitterPixels / glm::vec2(extent)]
        (Shader& shader, const Texture2D& fallback, const RenderGraphPassInputs& prepared) {
            const char* names[] = {"firstInput", "secondInput", "thirdInput", "fourthInput"};
            int available = 0;
            for (int i = 0; i < 4; ++i) {
                const auto* texture = prepared.sampledTexture(sources[i]);
                if (texture) available |= 1 << i;
                shader.setInt(names[i], i);
                context_.bindTexture2D(i, texture ? texture : &fallback);
            }
            shader.setInt("mode", static_cast<int>(mode));
            shader.setInt("available", available);
            shader.setInt("hasPrevious", hasPrevious ? 1 : 0);
            shader.setVec2("jitterUV", jitterUV.x, jitterUV.y);
            shader.setFloat("exposure", exposure);
        }, extra);
}

} // 命名空间 realtimerenderingengine 结束
