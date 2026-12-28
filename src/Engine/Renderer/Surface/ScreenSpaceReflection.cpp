#include "ScreenSpaceReflection.h"

#include <Assets/ShaderLibrary.h>
#include <Renderer/FullscreenQuad.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <RHI/Shader.h>
#include <limits>
#include <stdexcept>

NAMESPACE_START

struct ScreenSpaceReflectionMeasurement {
    std::unique_ptr<Texture2D> tiles;
    FrameBufferInfo framebuffer;
    std::unique_ptr<Buffer> totals;
    std::shared_ptr<const FrameSubmission> submission;
    bool ready = false;
};

namespace {

constexpr std::uint32_t measurementTileSize = 16;
constexpr BufferRange measurementRange{0, 4 * sizeof(std::uint32_t)};
constexpr TextureSubresourceRange baseLevel{0, 1, 0, 1};

float traceRoughnessLimit(const ScreenSpaceReflectionOptions& options) {
    return std::clamp(options.roughnessLimit, .05f, 1.f);
}

RenderGraphFramebufferViews makeReflectionTarget(RenderGraph& graph, const char* name, const TextureDesc& source) {
    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = source.width;
    desc.height = source.height;
    auto& color = desc.colors.emplace_back();
    color.sampler.minFilter = color.sampler.magFilter = TexelFilter::Nearest;
    color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    return graph.createTransientFramebuffer(name, desc);
}

void bindReflectionTexture(RenderContext& rhi, Shader& shader, const RenderGraphPassInputs& inputs,
    RenderGraphResourceHandle handle, const char* uniform, int slot) {
    const auto* texture = inputs.sampledTexture(handle);
    if (!texture || !rhi.bindPassTexture2D(slot, *texture))
        throw std::runtime_error("Screen-space reflection could not bind its inputs.");
    shader.setInt(uniform, slot);
}

template<class BindInputs>
RenderGraphPassResult drawReflectionPass(RenderContext& rhi, FrameBufferInfo& framebuffer, const Geometry& quad, Shader& shader,
    const char* name, BindInputs&& bindInputs) {
    if (!rhi.beginRendering(framebuffer)) return RenderGraphPassResult::Skipped;
    const bool drawn = runRenderCommand(name, [&] {
        rhi.setDepthStencilState({false, false});
        GraphicsPipeline pipeline;
        pipeline.shader = &shader;
        pipeline.rasterizationState.cullMode = CullMode::None;
        rhi.bindPipeline(pipeline);
        bindInputs();
        rhi.draw(quad, 0, 6);
    });
    const bool ended = runRenderCommand(name, [&] { rhi.endRendering(); });
    return rhi.checkErrors(name) && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
}

}

RenderGraphResourceHandle ScreenSpaceReflection::addTrace(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
    RenderGraphResourceHandle opaqueColor, RenderGraphResourceHandle depthHierarchy, RenderGraphResourceHandle normalRoughness,
    const CameraView& view, const ScreenSpaceReflectionOptions& options) {
    const auto source = graph.textureDescription(opaqueColor);
    if (!source || !depthHierarchy.isValid() || !normalRoughness.isValid()) return {};
    const auto shader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::ScreenSpaceReflectionShaderName()), ShaderPassType::Forward);
    if (!shader) return {};
    if (!quad_) quad_ = createFullscreenQuad(context);
    if (!quad_) return {};
    const auto colorPyramid = colorPyramid_.addPasses(graph, context, shaders, opaqueColor, view.projection);
    if (!colorPyramid.isValid()) return {};

    constexpr auto name = "scene/ssr-trace";
    const auto output = makeReflectionTarget(graph, name, *source);
    const auto trace = output.colors.front();
    const float maxDistance = std::clamp(options.maxDistance, .1f, 80.f);
    const float thickness = std::clamp(options.thickness, .001f, 2.f);
    const float roughnessLimit = traceRoughnessLimit(options);
    graph.addPass(name, {{depthHierarchy, TextureAccess::ShaderSample}, {normalRoughness, TextureAccess::ShaderSample},
        {colorPyramid, TextureAccess::ShaderSample}, {trace, TextureAccess::ColorAttachment}},
        [this, &graph, shader, framebuffer = output.framebuffer, depthHierarchy, normalRoughness, colorPyramid,
            view, maxDistance, thickness, roughnessLimit, name](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            auto* target = graph.framebufferTarget(framebuffer);
            if (!target) return RenderGraphPassResult::Skipped;
            return drawReflectionPass(*rhi, target->framebuffer(), *quad_, *shader, name, [&] {
                bindReflectionTexture(*rhi, *shader, inputs, depthHierarchy, "sceneDepthHierarchy", 0);
                bindReflectionTexture(*rhi, *shader, inputs, normalRoughness, "normalRoughness", 1);
                bindReflectionTexture(*rhi, *shader, inputs, colorPyramid, "opaqueRadiance", 2);
                shader->setMat4("projection", view.projection);
                shader->setMat4("inverseProjection", glm::inverse(view.projection));
                shader->setMat4("view", view.view);
                shader->setFloat("nearPlane", view.projectionNear());
                shader->setFloat("maxDistance", maxDistance);
                shader->setFloat("thickness", thickness);
                shader->setFloat("roughnessLimit", roughnessLimit);
            });
        });
    return trace;
}

RenderGraphResourceHandle ScreenSpaceReflection::addComposite(RenderGraph& graph, ShaderLibrary& shaders,
    RenderGraphResourceHandle opaqueColor, RenderGraphResourceHandle trace, const SceneReflectionTerms& surface,
    RenderGraphResourceHandle depthHierarchy, const CameraView& view, const ScreenSpaceReflectionOptions& options) {
    const auto source = graph.textureDescription(opaqueColor);
    if (!source || !trace.isValid() || !surface.probeSpecular.isValid() || !surface.response.isValid() ||
        !surface.normalRoughness.isValid() || !depthHierarchy.isValid() || !quad_) return {};
    const auto shader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::ScreenSpaceReflectionCompositeShaderName()), ShaderPassType::Forward);
    if (!shader) return {};
    constexpr auto name = "scene/ssr-composite";
    const auto output = makeReflectionTarget(graph, name, *source);
    graph.addPass(name, {{opaqueColor, TextureAccess::ShaderSample}, {trace, TextureAccess::ShaderSample},
        {surface.probeSpecular, TextureAccess::ShaderSample}, {surface.response, TextureAccess::ShaderSample},
        {depthHierarchy, TextureAccess::ShaderSample}, {surface.normalRoughness, TextureAccess::ShaderSample},
        {output.colors.front(), TextureAccess::ColorAttachment}},
        [this, &graph, shader, framebuffer = output.framebuffer, opaqueColor, trace, surface, name, depthHierarchy,
            inverseProjection = glm::inverse(view.projection), viewMatrix = view.view,
            roughnessLimit = traceRoughnessLimit(options)](RenderContext* rhi,
            const RenderGraphPassInputs& inputs) {
            auto* target = graph.framebufferTarget(framebuffer);
            if (!target) return RenderGraphPassResult::Skipped;
            return drawReflectionPass(*rhi, target->framebuffer(), *quad_, *shader, name, [&] {
                bindReflectionTexture(*rhi, *shader, inputs, opaqueColor, "opaqueColor", 0);
                bindReflectionTexture(*rhi, *shader, inputs, trace, "trace", 1);
                bindReflectionTexture(*rhi, *shader, inputs, surface.probeSpecular, "probeSpecular", 2);
                bindReflectionTexture(*rhi, *shader, inputs, surface.response, "reflectionResponse", 3);
                bindReflectionTexture(*rhi, *shader, inputs, depthHierarchy, "sceneDepthHierarchy", 4);
                bindReflectionTexture(*rhi, *shader, inputs, surface.normalRoughness, "normalRoughness", 5);
                shader->setMat4("inverseProjection", inverseProjection);
                shader->setMat4("view", viewMatrix);
                shader->setFloat("roughnessLimit", roughnessLimit);
            });
        });
    return output.colors.front();
}

std::shared_ptr<const ScreenSpaceReflectionMeasurement> ScreenSpaceReflection::addMeasurement(RenderGraph& graph,
    RenderContext& context, ShaderLibrary& shaders, RenderGraphResourceHandle trace, RenderGraphResourceHandle depthHierarchy,
    RenderGraphResourceHandle normalRoughness, const CameraView& view, const ScreenSpaceReflectionOptions& options) {
    const auto source = graph.textureDescription(trace);
    if (!source || !source->width || !source->height || !quad_ ||
        std::uint64_t(source->width) * source->height > (std::numeric_limits<std::uint32_t>::max)()) return {};
    const auto count = shaders.getScreenSpaceReflectionCountVariant(measurementTileSize);
    const auto reduce = shaders.getComputePass(ShaderHandle(ShaderLibrary::ScreenSpaceReflectionReduceShaderName()));
    if (!count || !reduce) return {};

    auto measurement = std::make_shared<ScreenSpaceReflectionMeasurement>();
    TextureDesc tileDesc;
    tileDesc.debugName = "scene/ssr-count-tiles";
    tileDesc.width = 1 + (source->width - 1) / measurementTileSize;
    tileDesc.height = 1 + (source->height - 1) / measurementTileSize;
    tileDesc.format = TextureFormat::RGBA32_Float;
    tileDesc.usage = TextureUsage::ColorAttachment | TextureUsage::Storage;
    tileDesc.sampler.minFilter = tileDesc.sampler.magFilter = TexelFilter::Nearest;
    measurement->tiles = context.createTexture2D(tileDesc);
    measurement->totals = context.createBuffer({measurementRange.byteSize, BufferUsage::Storage,
        BufferHostAccess::Readback, "scene/ssr-count-totals"});
    if (!measurement->tiles || !measurement->totals) return {};

    auto& tileAttachment = measurement->framebuffer.colorAttachments.emplace_back();
    tileAttachment.texture = measurement->tiles.get();
    tileAttachment.clearColor = glm::vec4(0.f);
    const auto tiles = graph.importTexture("scene/ssr-count-tiles", *measurement->tiles);
    const auto totals = graph.importBuffer("scene/ssr-count-totals", *measurement->totals);
    constexpr auto countName = "scene/ssr-count";
    graph.addPass(countName, {{trace, TextureAccess::ShaderSample}, {depthHierarchy, TextureAccess::ShaderSample},
        {normalRoughness, TextureAccess::ShaderSample}, RenderGraphResourceAccess::colorAttachment(tiles, tileAttachment)},
        [this, measurement, count, trace, depthHierarchy, normalRoughness, countName,
            inverseProjection = glm::inverse(view.projection), viewMatrix = view.view,
            roughnessLimit = traceRoughnessLimit(options)](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            return drawReflectionPass(*rhi, measurement->framebuffer, *quad_, *count, countName, [&] {
                bindReflectionTexture(*rhi, *count, inputs, trace, "trace", 0);
                bindReflectionTexture(*rhi, *count, inputs, depthHierarchy, "sceneDepthHierarchy", 1);
                bindReflectionTexture(*rhi, *count, inputs, normalRoughness, "normalRoughness", 2);
                count->setMat4("inverseProjection", inverseProjection);
                count->setMat4("view", viewMatrix);
                count->setFloat("roughnessLimit", roughnessLimit);
            });
        });
    graph.addPass("scene/ssr-reduce", {{tiles, TextureAccess::StorageRead, baseLevel},
        {totals, BufferAccess::StorageWrite, measurementRange}},
        [reduce, tiles, totals](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            return rhi->dispatch(*reduce, {{0, inputs.buffer(totals, measurementRange), measurementRange}}, {1, 1, 1},
                {{1, inputs.storageImage(tiles), {}}}) ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    // 图只在本帧统计完整写入后准备 HostRead。诊断失败不参与场景颜色合成。
    graph.addPass("scene/ssr-readback", {{totals, BufferAccess::HostRead, measurementRange}}, [measurement](RenderContext* rhi) {
        measurement->ready = true;
        measurement->submission = rhi->recordingSubmission();
        return RenderGraphPassResult::Success;
    }, RenderGraphPassPurpose::SideEffect);
    return measurement;
}

std::optional<ScreenSpaceReflectionMetrics> readScreenSpaceReflectionMeasurement(RenderContext& context,
    const ScreenSpaceReflectionMeasurement& measurement) {
    if (!measurement.ready || (measurement.submission && !measurement.submission->submitted)) return {};
    std::array<std::uint32_t, 4> counts{};
    if (!context.readBuffer(*measurement.totals, measurementRange, counts.data())) return {};
    return ScreenSpaceReflectionMetrics{counts[0], counts[1]};
}

NAMESPACE_END
