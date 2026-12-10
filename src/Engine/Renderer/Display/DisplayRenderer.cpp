#include "DisplayRenderer.h"
#include <Assets/ShaderLibrary.h>
#include <Renderer/FullscreenQuad.h>
#include <Renderer/RenderFrameOptions.h>
#include <RHI/Shader.h>
#include <cmath>

namespace realtimerenderingengine {

DisplayRenderer::DisplayRenderer(RenderContext& context, ShaderLibrary& shaders)
    : context_(context), shaders_(shaders) {}

DisplayRenderer::~DisplayRenderer() = default;

FrameColorCandidates DisplayRenderer::render(RenderGraph& graph, const FrameColorCandidates& hdr,
    int width, int height, const DisplayOptions& options) {
    if (!options.enabled || hdr.empty() || !hdr.front().isValid()) return {};
    if (!quad_) quad_ = createFullscreenQuad(context_);
    if (!quad_) return {};

    const float exposure = std::isfinite(options.exposure) ? options.exposure : DisplayOptions{}.exposure;
    const auto toneMap = addPass(graph, hdr, width, height, "display/tone-map", ShaderLibrary::ToneMapShaderName(),
        [exposure](Shader& shader, const Texture2D&) { shader.setFloat("exposure", exposure); });
    if (!toneMap.isValid()) return {};

    FrameColorCandidates outputs{toneMap};
    if (options.antiAliasing == DisplayAntiAliasing::FXAA) {
        const auto fxaa = addPass(graph, {toneMap}, width, height, "display/fxaa", ShaderLibrary::FxaaShaderName(),
            [](Shader& shader, const Texture2D& input) {
                shader.setVec2("pixelSize", 1.0f / input.width(), 1.0f / input.height());
            });
        if (fxaa.isValid()) outputs.push_back(fxaa);
    }
    return outputs;
}

RenderGraphResourceHandle DisplayRenderer::addPass(RenderGraph& graph, const FrameColorCandidates& inputs,
    int width, int height, const char* name, const char* technique,
    const std::function<void(Shader&, const Texture2D&)>& setParameters) {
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
    resources.emplace_back(output.colors.front(), TextureAccess::ColorAttachment);

    graph.addPass(name, std::move(resources),
        [this, &graph, inputs, framebuffer = output.framebuffer, shader, name, setParameters](RenderContext* context,
            const RenderGraphPassInputs& passInputs) {
            const auto* input = resolveSampledFrameColor(passInputs, inputs);
            auto* target = graph.framebufferTarget(framebuffer);
            if (!input || !target || !context->beginRendering(target->framebuffer())) return RenderGraphPassResult::Skipped;
            DepthStencilState depth;
            depth.depthTest = depth.depthWrite = false;
            context->setDepthStencilState(depth);
            GraphicsPipeline pipeline;
            pipeline.shader = shader.get();
            pipeline.rasterizationState.cullMode = CullMode::None;
            context->bindPipeline(pipeline);
            shader->setInt("screenTexture", 0);
            setParameters(*shader, *input);
            context->bindTexture2D(0, input);
            context->draw(*quad_, 0, 6);
            context->endRendering();
            return context->checkErrors(name) ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    return output.colors.front();
}

} // 命名空间 realtimerenderingengine 结束
