#include "LuminanceMeter.h"

#include <Assets/ShaderLibrary.h>
#include <Renderer/FullscreenQuad.h>
#include <Renderer/RenderCommand.h>
#include <RHI/Shader.h>
#include <algorithm>
#include <cmath>
#include <limits>

NAMESPACE_START

namespace {
struct alignas(16) PercentileWindow {
    std::uint32_t firstSample;
    std::uint32_t endSample;
    float firstWeight;
    float lastWeight;
};
static_assert(sizeof(PercentileWindow) == 16);

constexpr BufferRange histogramRange{0, LuminanceMeter::binCount * sizeof(std::uint32_t)};
constexpr BufferRange percentileBytes{0, sizeof(PercentileWindow)};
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

PercentileWindow percentileWindow(std::uint32_t samples, glm::vec2 range) {
    struct SamplePosition {
        std::uint32_t index;
        double fraction;
    };
    const auto samplePosition = [samples](float percentile) {
        const auto count = static_cast<double>(samples);
        const auto endpoint = static_cast<double>(percentile);
        double index = std::floor(endpoint * count);
        // 融合乘加保留乘积靠近整数时的余数，即使像素数接近 uint32 上限。
        double fraction = std::fma(endpoint, count, -index);
        if (fraction < 0.0) {
            --index;
            fraction += 1.0;
        }
        return SamplePosition{static_cast<std::uint32_t>(index), fraction};
    };
    const auto first = samplePosition(range.x);
    const auto last = samplePosition(range.y);
    const auto end = last.index + static_cast<std::uint32_t>(last.fraction > 0.0);
    const double width = static_cast<double>(last.index - first.index) + last.fraction - first.fraction;
    // 不足一个样本的区间没有完整样本。将边缘权重归一化，避免转换到 float 后丢失窄区间。
    const double unit = (std::min)(width, 1.0);
    const bool oneSample = end - first.index == 1;
    const double firstWeight = oneSample ? width : 1.0 - first.fraction;
    const double lastWeight = last.fraction > 0.0 ? last.fraction : 1.0;
    return {first.index, end, static_cast<float>(firstWeight / unit),
        oneSample ? 0.f : static_cast<float>(lastWeight / unit)};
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
    return schedule(graph, source, {});
}

LuminanceMeterResult LuminanceMeter::schedule(RenderGraph& graph, RenderGraphResourceHandle source,
    const LuminanceMeterOptions& options) {
    const auto description = graph.textureDescription(source);
    if (!description) return {};
    const auto& desc = *description;
    constexpr auto maxExtent = static_cast<std::uint32_t>((std::numeric_limits<int>::max)());
    if (!desc.width || !desc.height || desc.width > maxExtent || desc.height > maxExtent ||
        desc.kind != TextureKind::TwoD || desc.samples != 1 || !isLinearColorFormat(desc.format)) return {};
    const bool sampled = options.histogramInput == LuminanceHistogramInput::Sampled;
    const bool canReadHistogram = sampled ? hasUsage(desc.usage, TextureUsage::Sampled) :
        validStorageImageDesc(desc) && desc.format == TextureFormat::RGBA32_Float;
    if (canReadHistogram && std::uint64_t{desc.width} * desc.height <= (std::numeric_limits<std::uint32_t>::max)() &&
        context_.supportsStorageImageFormat(TextureFormat::RGBA32_Float)) {
        auto result = scheduleHistogram(graph, source, desc, options);
        if (result.measurement.isValid()) return result;
    }
    if (hasUsage(desc.usage, TextureUsage::Sampled)) return scheduleRaster(graph, source, desc);
    return {};
}

LuminanceMeterResult LuminanceMeter::scheduleHistogram(RenderGraph& graph, RenderGraphResourceHandle source, const TextureDesc& desc,
    const LuminanceMeterOptions& options) {
    const auto clear = shaders_.getComputePass(ShaderHandle(ShaderLibrary::LuminanceClearShaderName(), meterDefines()));
    const bool sampled = options.histogramInput == LuminanceHistogramInput::Sampled;
    auto accumulateDefines = meterDefines();
    if (sampled) accumulateDefines.emplace_back("ENGINE_METER_SAMPLED_INPUT");
    const auto accumulate = shaders_.getComputePass(ShaderHandle(sampled ? ShaderLibrary::LuminanceSampledHistogramShaderName() :
        ShaderLibrary::LuminanceHistogramShaderName(), std::move(accumulateDefines)));
    const auto reduce = shaders_.getComputePass(ShaderHandle(ShaderLibrary::LuminanceReduceShaderName(), meterDefines()));
    if (!clear || !accumulate || !reduce) return {};
    if (!histogram_) {
        histogram_ = context_.createBuffer({histogramRange.byteSize, BufferUsage::Storage, BufferHostAccess::Readback, "luminance/histogram"});
    }
    auto range = options.includedPercentiles;
    if (!(range.x >= 0.f && range.x < range.y && range.y <= 1.f)) range = glm::vec2(0.f, 1.f);
    const auto pixels = static_cast<std::uint32_t>(std::uint64_t{desc.width} * desc.height);
    if (!percentileBuffer_ || pixels != percentilePixels_ || range != percentileRange_) {
        const auto params = percentileWindow(pixels, range);
        auto buffer = context_.createBuffer({percentileBytes.byteSize, BufferUsage::Storage, BufferHostAccess::None,
            "luminance/percentiles"}, &params);
        if (!buffer) return {};
        percentileBuffer_ = std::move(buffer);
        percentileRange_ = range;
        percentilePixels_ = pixels;
    }
    if (!histogram_ || !prepareOutput(true)) return {};

    // 清零前覆盖上一批次的直方图访问，当前帧不依赖旧的桶值。
    const auto bins = graph.importBuffer("luminance bins", *histogram_, histogramRange, BufferAccess::StorageReadWrite, false);
    const auto measurement = graph.importTexture("luminance measurement", *output_);
    const auto percentiles = graph.importBuffer("luminance percentiles", *percentileBuffer_, percentileBytes,
        BufferAccess::Undefined);
    graph.addPass("clear luminance histogram", {{bins, BufferAccess::StorageWrite, histogramRange}},
        [clear, bins](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            return passResult(rhi->dispatch(*clear, {{0, inputs.buffer(bins, histogramRange), histogramRange}}, {1, 1, 1}));
        });
    const auto local = accumulate->layout().localSize;
    const std::array<std::uint32_t, 3> groups{ceilDivide(desc.width, local[0]), ceilDivide(desc.height, local[1]), 1};
    const auto sourceAccess = sampled ? TextureAccess::ShaderSample : TextureAccess::StorageRead;
    // 采样器绑定完整视图，着色器从该视图显式读取 mip 0。存储读取只转换单层。
    const auto sourceRange = sampled ? TextureSubresourceRange{} : baseLevel;
    graph.addPass("accumulate luminance histogram", {{source, sourceAccess, sourceRange},
        {bins, BufferAccess::StorageReadWrite, histogramRange}}, [accumulate, source, bins, groups, sampled](RenderContext* rhi,
        const RenderGraphPassInputs& inputs) {
            const ComputeBufferBinding buckets{0, inputs.buffer(bins, histogramRange), histogramRange};
            if (sampled)
                return passResult(rhi->dispatch(*accumulate, {buckets}, groups, {}, {{1, inputs.sampledTexture(source)}}));
            return passResult(rhi->dispatch(*accumulate, {buckets}, groups, {{1, inputs.storageImage(source), {}}}));
        });
    graph.addPass("reduce luminance histogram", {{bins, BufferAccess::StorageRead, histogramRange},
        {percentiles, BufferAccess::StorageRead, percentileBytes}, {measurement, TextureAccess::StorageWrite, baseLevel}},
        [reduce, bins, percentiles, measurement](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            const std::vector<ComputeBufferBinding> buffers{{0, inputs.buffer(bins, histogramRange), histogramRange},
                {2, inputs.buffer(percentiles, percentileBytes), percentileBytes}};
            return passResult(rhi->dispatch(*reduce, buffers, {1, 1, 1}, {{1, inputs.storageImage(measurement), {}}}));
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
                const bool success = recordAndEndRendering(*rhi, "Raster luminance reduction", [&] {
                    GraphicsPipeline pipeline;
                    pipeline.shader = shader.get();
                    pipeline.rasterizationState.cullMode = CullMode::None;
                    rhi->setDepthStencilState({false, false});
                    rhi->bindPipeline(pipeline);
                    shader->setInt("sourceImage", 0);
                    shader->setInt("finalLevel", final ? 1 : 0);
                    rhi->bindTexture2D(0, texture);
                    rhi->draw(*quad_, 0, 6);
                });
                return passResult(success);
            });
        if (final) return {LuminanceMeterPath::Raster, color, {}, nullptr};
        initial = false;
        previous = color;
    }
}

NAMESPACE_END
