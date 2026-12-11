#include "LuminanceMeter.h"

#include <Assets/ShaderLibrary.h>
#include <Renderer/FullscreenQuad.h>
#include <RHI/Shader.h>
#include <limits>

NAMESPACE_START

namespace {
constexpr BufferRange histogramRange{0, LuminanceMeter::binCount * sizeof(std::uint32_t)};
constexpr TextureSubresourceRange baseLevel{0, 1, 0, 1};

const std::vector<std::string>& meterDefines() {
    static const std::vector<std::string> defines{
        "ENGINE_METER_BINS " + std::to_string(LuminanceMeter::binCount),
        "ENGINE_METER_MIN_LOG " + std::to_string(LuminanceMeter::minLogLuminance),
        "ENGINE_METER_MAX_LOG " + std::to_string(LuminanceMeter::maxLogLuminance),
        "ENGINE_METER_MID_GRAY " + std::to_string(LuminanceMeter::middleGray)
    };
    return defines;
}

std::uint32_t ceilDivide(std::uint32_t value, std::uint32_t divisor) {
    return value / divisor + (value % divisor != 0);
}

RenderGraphPassResult passResult(bool succeeded) {
    return succeeded ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
}
}

bool LuminanceMeter::prepareOutput(bool storage) {
    if (output_ && (!storage || hasUsage(output_->desc().usage, TextureUsage::Storage))) return true;
    TextureDesc desc;
    desc.debugName = "luminance/measurement";
    desc.width = desc.height = 1;
    desc.format = TextureFormat::RGBA32_Float;
    desc.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled;
    if (storage) desc.usage = desc.usage | TextureUsage::Storage;
    auto candidate = context_.createTexture(desc);
    if (!candidate) return false;
    FrameBufferInfo framebuffer;
    ColorAttachment color;
    color.texture = candidate.get();
    color.clearColor = glm::vec4(0.f);
    framebuffer.colorAttachments.push_back(color);
    outputFramebuffer_ = std::move(framebuffer);
    output_ = std::move(candidate);
    return true;
}

LuminanceMeterResult LuminanceMeter::schedule(RenderGraph& graph, RenderGraphResourceHandle source) {
    const auto description = graph.textureDescription(source);
    if (!description) return {};
    const auto& desc = *description;
    constexpr auto maxExtent = static_cast<std::uint32_t>((std::numeric_limits<int>::max)());
    if (!desc.width || !desc.height || desc.width > maxExtent || desc.height > maxExtent ||
        desc.kind != TextureKind::TwoD || desc.samples != 1 || !isLinearColorFormat(desc.format)) return {};
    if (validStorageImageDesc(desc) && desc.format == TextureFormat::RGBA32_Float &&
        std::uint64_t{desc.width} * desc.height <= (std::numeric_limits<std::uint32_t>::max)() &&
        context_.supportsStorageImageFormat(desc.format)) {
        auto result = scheduleHistogram(graph, source, desc);
        if (result.measurement.isValid()) return result;
    }
    if (hasUsage(desc.usage, TextureUsage::Sampled)) return scheduleRaster(graph, source, desc);
    return {};
}

LuminanceMeterResult LuminanceMeter::scheduleHistogram(RenderGraph& graph, RenderGraphResourceHandle source, const TextureDesc& desc) {
    const auto clear = shaders_.getComputePass(ShaderHandle(ShaderLibrary::LuminanceClearShaderName(), meterDefines()));
    const auto accumulate = shaders_.getComputePass(ShaderHandle(ShaderLibrary::LuminanceHistogramShaderName(), meterDefines()));
    const auto reduce = shaders_.getComputePass(ShaderHandle(ShaderLibrary::LuminanceReduceShaderName(), meterDefines()));
    if (!clear || !accumulate || !reduce) return {};
    if (!histogram_) {
        histogram_ = context_.createBuffer({histogramRange.byteSize, BufferUsage::Storage, BufferHostAccess::Readback, "luminance/histogram"});
    }
    if (!histogram_ || !prepareOutput(true)) return {};

    // 清零前覆盖上一批次的直方图访问，当前帧不依赖旧的桶值。
    const auto bins = graph.importBuffer("luminance bins", *histogram_, histogramRange, BufferAccess::StorageReadWrite, false);
    const auto measurement = graph.importTexture("luminance measurement", *output_);
    graph.addPass("clear luminance histogram", {{bins, BufferAccess::StorageWrite, histogramRange}},
        [clear, bins](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            return passResult(rhi->dispatch(*clear, {{0, inputs.buffer(bins, histogramRange), histogramRange}}, {1, 1, 1}));
        });
    const auto local = accumulate->layout().localSize;
    const std::array<std::uint32_t, 3> groups{ceilDivide(desc.width, local[0]), ceilDivide(desc.height, local[1]), 1};
    graph.addPass("accumulate luminance histogram", {{source, TextureAccess::StorageRead, baseLevel},
        {bins, BufferAccess::StorageReadWrite, histogramRange}}, [accumulate, source, bins, groups](RenderContext* rhi,
        const RenderGraphPassInputs& inputs) {
            return passResult(rhi->dispatch(*accumulate, {{0, inputs.buffer(bins, histogramRange), histogramRange}}, groups,
                {{1, inputs.storageImage(source), {}}}));
        });
    graph.addPass("reduce luminance histogram", {{bins, BufferAccess::StorageRead, histogramRange},
        {measurement, TextureAccess::StorageWrite, baseLevel}}, [reduce, bins, measurement](RenderContext* rhi,
        const RenderGraphPassInputs& inputs) {
            return passResult(rhi->dispatch(*reduce, {{0, inputs.buffer(bins, histogramRange), histogramRange}}, {1, 1, 1},
                {{1, inputs.storageImage(measurement), {}}}));
        });
    return {LuminanceMeterPath::Histogram, measurement, bins, histogram_.get()};
}

LuminanceMeterResult LuminanceMeter::scheduleRaster(RenderGraph& graph, RenderGraphResourceHandle source, const TextureDesc& desc) {
    auto initialDefines = meterDefines();
    initialDefines.push_back("ENGINE_METER_FIRST_LEVEL");
    const auto firstShader = shaders_.getPassStrict(ShaderHandle(ShaderLibrary::LuminanceRasterShaderName(), std::move(initialDefines)),
        ShaderPassType::Forward);
    const auto reduceShader = shaders_.getPassStrict(ShaderHandle(ShaderLibrary::LuminanceRasterShaderName(), meterDefines()),
        ShaderPassType::Forward);
    if (!firstShader || !reduceShader || !prepareOutput(false)) return {};
    if (!quad_) quad_ = createFullscreenQuad(context_);
    if (!quad_) return {};

    auto previous = source;
    auto width = desc.width;
    auto height = desc.height;
    bool initial = true;
    for (;;) {
        width = ceilDivide(width, 2);
        height = ceilDivide(height, 2);
        const bool final = width == 1 && height == 1;
        RenderGraphResourceHandle color;
        RenderGraphFramebufferHandle framebuffer;
        if (final) {
            color = graph.importTexture("luminance measurement", *output_);
        } else {
            RenderTargetDesc target;
            target.debugName = "luminance/raster level";
            target.width = static_cast<int>(width);
            target.height = static_cast<int>(height);
            target.colors.emplace_back();
            const auto views = graph.createTransientFramebuffer("luminance raster level", target);
            color = views.colors.front();
            framebuffer = views.framebuffer;
        }
        const auto shader = initial ? firstShader : reduceShader;
        graph.addPass("downsample luminance", {{previous, TextureAccess::ShaderSample}, {color, TextureAccess::ColorAttachment}},
            [this, &graph, framebuffer, previous, shader, final](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
                const auto* texture = inputs.sampledTexture(previous);
                auto* intermediate = final ? nullptr : graph.framebufferTarget(framebuffer);
                auto* output = final ? &outputFramebuffer_ : (intermediate ? &intermediate->framebuffer() : nullptr);
                if (!texture || !output || !rhi->beginRendering(*output)) return RenderGraphPassResult::Failed;
                GraphicsPipeline pipeline;
                pipeline.shader = shader.get();
                pipeline.rasterizationState.cullMode = CullMode::None;
                rhi->setDepthStencilState({false, false});
                rhi->bindPipeline(pipeline);
                shader->setInt("sourceImage", 0);
                shader->setInt("finalLevel", final ? 1 : 0);
                rhi->bindTexture2D(0, texture);
                rhi->draw(*quad_, 0, 6);
                rhi->endRendering();
                return passResult(rhi->checkErrors("Raster luminance reduction"));
            });
        if (final) return {LuminanceMeterPath::Raster, color, {}, nullptr};
        initial = false;
        previous = color;
    }
}

NAMESPACE_END
