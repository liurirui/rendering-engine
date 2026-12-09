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

RenderGraphResourceHandle DisplayRenderer::render(RenderGraph& graph, const FrameColorCandidates& hdr,
    int width, int height, const DisplayOptions& options) {
    if (!options.enabled || hdr.empty() || !hdr.front().isValid()) return {};
    const auto shader = shaders_.getPassStrict(ShaderHandle(ShaderLibrary::ToneMapShaderName()), ShaderPassType::Forward);
    if (!shader) return {};
    if (!quad_) quad_ = createFullscreenQuad(context_);
    if (!quad_) return {};
    const char* name = "display/tone-map";

    RenderGraphTextureDesc desc;
    desc.target.debugName = name;
    desc.target.width = width;
    desc.target.height = height;
    RenderTargetColorDesc color;
    color.format = TextureFormat::RGBA16_Float;
    color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    desc.target.colors.push_back(color);
    const auto output = graph.createTransientRenderTarget(name, desc);
    std::vector<RenderGraphResourceAccess> resources;
    for (const auto candidate : hdr) resources.push_back(RenderGraphResourceAccess::sampleIfWritten(candidate));
    resources.emplace_back(output, TextureAccess::ColorAttachment);

    const float exposure = std::isfinite(options.exposure) ? options.exposure : DisplayOptions{}.exposure;
    graph.addPass(name, this, std::move(resources),
        [this, &graph, hdr, output, shader, name, exposure](RenderContext* context) {
            const auto* input = resolveFrameColor(graph, hdr);
            auto* target = graph.getRenderTarget(output);
            if (!input || !target || !context->beginRendering(target->framebuffer())) return;
            DepthStencilState depth;
            depth.depthTest = depth.depthWrite = false;
            context->setDepthStencilState(depth);
            GraphicsPipeline pipeline;
            pipeline.shader = shader.get();
            pipeline.rasterizationState.cullMode = CullMode::None;
            context->bindPipeline(pipeline);
            shader->setInt("screenTexture", 0);
            shader->setFloat("exposure", exposure);
            context->bindTexture2D(0, input);
            context->draw(*quad_, 0, 6);
            context->endRendering();
            if (context->checkErrors(name)) graph.markWritten(output);
        });
    return output;
}

} // namespace realtimerenderingengine
