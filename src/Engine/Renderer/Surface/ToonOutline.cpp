#include "ToonOutline.h"

#include <Assets/ShaderLibrary.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <RHI/Shader.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

NAMESPACE_START

namespace {
using Access = RenderGraphResourceAccess;

RenderTargetDesc outlineTarget(const char* name, glm::ivec2 size, unsigned colorCount) {
    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = size.x;
    desc.height = size.y;
    desc.depth.enabled = false;
    desc.colors.resize(colorCount);
    for (auto& color : desc.colors) {
        color.format = TextureFormat::RGBA16_Float;
        color.sampler.minFilter = color.sampler.magFilter = TexelFilter::Nearest;
    }
    return desc;
}

void bindOutlineTexture(RenderContext& context, Shader& shader, const RenderGraphPassInputs& inputs,
    RenderGraphResourceHandle handle, const char* name, unsigned slot) {
    const auto* texture = inputs.sampledTexture(handle);
    if (!texture || !context.bindPassTexture2D(slot, *texture))
        throw std::runtime_error("Could not bind Toon outline input.");
    shader.setInt(name, slot);
}

template <class Draw>
RenderGraphPassResult drawOutlinePass(RenderContext& context, FrameBufferInfo& target, const char* name, Draw&& draw) {
    if (!context.beginRendering(target)) return RenderGraphPassResult::Skipped;
    const bool drawn = runRenderCommand(name, std::forward<Draw>(draw));
    const bool ended = runRenderCommand(name, [&] { context.endRendering(); });
    const bool clean = context.checkErrors(name);
    return drawn && ended && clean ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
}
}

RenderGraphFramebufferViews createToonOutlineCapture(RenderGraph& graph, RenderContext& context, glm::ivec2 extent) {
    const auto device = context.deviceInfo();
    if (!device || !device->independentColorWrites || device->maxSimultaneousColorOutputs < 4) return {};
    auto desc = outlineTarget("toon outline surfaces", extent, 2);
    desc.colors[1].format = TextureFormat::RGBA32_Float;
    if (!SupportsRenderTargetSamples(context, desc)) return {};
    return graph.createTransientFramebuffer("scene/toon-outline-capture", desc);
}

void addToonOutline(RenderGraph& graph, ShaderLibrary& shaders, const Geometry& quad,
    const RenderGraphFramebufferViews& surface, const CameraView& view, glm::vec2 displayPixelsPerScenePixel,
    float maxWidth, RenderGraphResourceHandle sceneColor, RenderGraphResourceHandle sceneDepth, FrameBufferInfo& composite) {
    const auto scene = graph.textureDescription(sceneColor);
    if (!scene || surface.colors.empty()) return;
    auto edgeShader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::ToonOutlineEdgeShaderName()), ShaderPassType::Forward);
    auto compositeShader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::ToonOutlineCompositeShaderName()), ShaderPassType::Forward);
    if (!edgeShader || !compositeShader) return;
    const glm::vec2 depthProjection(view.projection[2][2], view.projection[3][2]);
    const auto seeds = graph.createTransientFramebuffer("scene/toon-outline-seeds",
        outlineTarget("toon outline seeds", {scene->width, scene->height}, 1));
    graph.addPass("scene/toon-outline-edges", {{sceneDepth, TextureAccess::ShaderSample},
        {surface.colors[0], TextureAccess::ShaderSample}, {surface.colors[1], TextureAccess::ShaderSample},
        {seeds.colors[0], TextureAccess::ColorAttachment}},
        [&graph, &quad, shader = std::move(edgeShader), seeds, surface, sceneDepth, depthProjection]
        (RenderContext* context, const RenderGraphPassInputs& inputs) {
            auto* target = graph.framebufferTarget(seeds.framebuffer);
            if (!target) return RenderGraphPassResult::Skipped;
            return drawOutlinePass(*context, target->framebuffer(), "Toon outline edges", [&] {
                context->setDepthStencilState({false, false});
                GraphicsPipeline pipeline;
                pipeline.shader = shader.get();
                pipeline.rasterizationState.cullMode = CullMode::None;
                context->bindPipeline(pipeline);
                bindOutlineTexture(*context, *shader, inputs, sceneDepth, "sceneDepth", 0);
                bindOutlineTexture(*context, *shader, inputs, surface.colors[0], "outlineNormalWidth", 1);
                bindOutlineTexture(*context, *shader, inputs, surface.colors[1], "outlineColor", 2);
                shader->setVec2("projectionDepth", depthProjection);
                context->draw(quad, 0, 6);
            });
        });

    const auto seed = seeds.colors[0];
    const int searchRadius = int(std::ceil((maxWidth + .5f) / std::min(displayPixelsPerScenePixel.x, displayPixelsPerScenePixel.y)));
    graph.addPass("scene/toon-outline-composite", {{sceneDepth, TextureAccess::ShaderSample}, Access::sampleIfWritten(seed),
        Access::colorAttachment(sceneColor, composite.colorAttachments.front())},
        [&quad, shader = std::move(compositeShader), &composite, sceneDepth, seed,
            displayPixelsPerScenePixel, searchRadius](RenderContext* context, const RenderGraphPassInputs& inputs) {
            if (!inputs.sampledTexture(seed)) return RenderGraphPassResult::Skipped;
            return drawOutlinePass(*context, composite, "Toon outline composite", [&] {
                context->setDepthStencilState({false, false});
                GraphicsPipeline pipeline;
                pipeline.shader = shader.get();
                pipeline.rasterizationState.cullMode = CullMode::None;
                BlendState over;
                over.enabled = true;
                over.srcColor = BlendFactor::SrcAlpha;
                pipeline.rasterizationState.blendState.attachmentsBlendState = {{0, over}};
                context->bindPipeline(pipeline);
                bindOutlineTexture(*context, *shader, inputs, sceneDepth, "sceneDepth", 0);
                bindOutlineTexture(*context, *shader, inputs, seed, "outlineSeeds", 1);
                shader->setVec2("displayPixelsPerScenePixel", displayPixelsPerScenePixel);
                shader->setInt("searchRadius", searchRadius);
                context->draw(quad, 0, 6);
            });
        });
}

NAMESPACE_END
