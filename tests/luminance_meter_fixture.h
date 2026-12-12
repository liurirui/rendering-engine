#pragma once

#include "compute_buffer_fixture.h"
#include <Engine/Renderer/Display/LuminanceMeter.h>
#include <Engine/Renderer/RenderTargetPool.h>
#include <glm/gtc/packing.hpp>
#include <cmath>

namespace compute_test {

template<class BeginFrame, class SubmitFrame, class ReadPixel>
void verifyLuminanceMeter(RenderContext& context, const char* backend, bool verifyHistogram, BeginFrame beginFrame,
    SubmitFrame submitFrame, ReadPixel readPixel) {
    ShaderLibrary shaders(context);
    shaders.setRootPath(".");
    LuminanceMeter meter(context, shaders);
    RenderTargetPool targets(context);
    constexpr float binWidth = (LuminanceMeter::maxLogLuminance - LuminanceMeter::minLogLuminance) / LuminanceMeter::binCount;
    const auto meterFrame = [&](bool useStorage, bool uniformScene, std::optional<glm::vec2> sampledPercentiles = std::nullopt,
        std::uint32_t width = 17, std::uint32_t height = 13) {
        constexpr std::array<std::uint32_t, 4> buckets{4, 12, 20, 28};
        std::array<std::uint32_t, LuminanceMeter::binCount> expectedBins{};
        std::vector<glm::vec4> pixels;
        pixels.reserve(width * height);
        double logSum = 0;
        for (std::uint32_t y = 0; y < height; ++y) {
            for (std::uint32_t x = 0; x < width; ++x) {
                const auto bucket = uniformScene ? buckets[1] : buckets[(x + 3 * y) % buckets.size()];
                ++expectedBins[bucket];
                // 夹具使用各桶中心对应的线性灰度，直方图的量化与光栅均值应完全对齐。
                const float logValue = LuminanceMeter::minLogLuminance + (bucket + .5f) * binWidth;
                logSum += logValue;
                pixels.emplace_back(glm::vec3(std::exp2(logValue)), 1.f);
            }
        }

        const bool sampledHistogram = sampledPercentiles.has_value() && verifyHistogram;
        TextureDesc desc;
        desc.debugName = "tests/luminance-input";
        desc.width = width;
        desc.height = height;
        desc.format = sampledHistogram ? TextureFormat::RGBA16_Float : TextureFormat::RGBA32_Float;
        if (sampledHistogram) desc.mipLevels = 3; // 上传会生成下级 mip，直方图仍只统计基级 221 像素。
        desc.usage = useStorage ? TextureUsage::Sampled | TextureUsage::Storage : TextureUsage::Sampled;
        std::vector<std::uint64_t> halfPixels;
        TextureUpload2D upload{pixels.data(), pixels.size() * sizeof(glm::vec4)};
        if (sampledHistogram) {
            halfPixels.reserve(pixels.size());
            for (const auto pixel : pixels) halfPixels.push_back(glm::packHalf4x16(pixel));
            upload = {halfPixels.data(), halfPixels.size() * sizeof(std::uint64_t)};
        }
        const auto input = context.createTexture(desc, &upload);
        require(input != nullptr, "luminance input texture allocation failed");
        RenderGraph graph(&targets);
        const auto source = graph.importTexture("luminance HDR", *input, true);
        beginFrame();
        const auto result = sampledPercentiles ? meter.schedule(graph, source,
            {LuminanceHistogramInput::Sampled, *sampledPercentiles}) : meter.schedule(graph, source);
        const bool expectsHistogram = useStorage || sampledHistogram;
        const auto expectedPath = expectsHistogram ? LuminanceMeterPath::Histogram : LuminanceMeterPath::Raster;
        require(result.path == expectedPath && result.measurement.isValid(), "unexpected luminance pipeline or fallback");
        const auto exportHandle = graph.exportTexture("exposure measurement", {result.measurement});
        const BufferRange histogramRange{0, sizeof(expectedBins)};
        if (expectsHistogram) {
            require(result.histogram.isValid() && result.histogramBuffer, "histogram result is missing its storage buffer");
            graph.addPass("read luminance buckets", {{result.histogram, BufferAccess::HostRead, histogramRange}},
                [](RenderContext*) { return RenderGraphPassResult::Success; }, RenderGraphPassPurpose::SideEffect);
        } else {
            require(!result.histogramBuffer && !result.histogram.isValid(), "raster reduction allocated a histogram result");
        }
        require(graph.executeForOutputs(&context) && graph.stats().failedPassCount == 0 && graph.stats().skippedPassCount == 0,
            "luminance RenderGraph did not complete");
        const auto* measurement = graph.exportedTexture(exportHandle);
        require(measurement && measurement->width() == 1 && measurement->height() == 1, "luminance measurement did not reach 1x1");
        submitFrame();

        if (expectsHistogram) {
            std::array<std::uint32_t, LuminanceMeter::binCount> counts{};
            require(context.readBuffer(*result.histogramBuffer, histogramRange, counts.data()) && counts == expectedBins,
                "histogram buckets differ from CPU counts or retained a previous frame");
        }
        const auto measured = readPixel(*measurement, 0, 0);
        double expectedCount = width * height;
        if (sampledHistogram) {
            // 按排序后的样本位置累加，通过区间重叠给两端样本保留部分权重。
            const double first = double(sampledPercentiles->x) * (width * height);
            const double last = double(sampledPercentiles->y) * (width * height);
            expectedCount = last - first;
            unsigned sortedIndex = 0;
            logSum = 0.0;
            for (const auto bucket : buckets) {
                for (unsigned entry = 0; entry < expectedBins[bucket]; ++entry, ++sortedIndex) {
                    const double overlap = (std::max)(0.0, (std::min)(last, double(sortedIndex + 1)) -
                        (std::max)(first, double(sortedIndex)));
                    logSum += overlap * (LuminanceMeter::minLogLuminance + (bucket + .5f) * binWidth);
                }
            }
        }
        const auto expectedMean = static_cast<float>(logSum / expectedCount);
        const auto expectedExposure = LuminanceMeter::middleGray / std::exp2(expectedMean);
        require(std::abs(measured.r - expectedMean) < .0002f && measured.g == width * height &&
            std::abs(measured.b - expectedExposure) < .0002f && measured.a == 1.f,
            "GPU log luminance, sample count, or instantaneous exposure differs from the CPU result");
        const char* resultName = sampledHistogram ? " sampled/trimmed histogram" : (useStorage ? " histogram" : " raster luminance");
        std::cout << backend << resultName;
        if (sampledPercentiles && !sampledHistogram) std::cout << " after sampled histogram request";
        std::cout << ": " << measured.g
            << " pixels, meanLog=" << measured.r << ", exposure=" << measured.b;
        if (expectsHistogram) {
            std::cout << ", buckets";
            for (const auto bucket : buckets) std::cout << ' ' << bucket << '=' << expectedBins[bucket];
        }
        std::cout << '\n';
    };

    if (verifyHistogram) {
        meterFrame(true, false);
        meterFrame(true, true); // 复用直方图，第二帧只写一个桶，其余桶应已清零。
        meterFrame(false, false, glm::vec2(.11f, .83f));
        meterFrame(false, false, glm::vec2(.36f, .94f));
        // 两个端点若先乘像素数再舍入成单精度，会落到同一个值。
        meterFrame(false, false, glm::vec2(.8000001907348633f, .8000002503395081f));
        // 两端跨过 111/221，分位域中的单精度桶边界会丢掉另一桶。
        const glm::vec2 acrossBins(.5022624135017395f, .5022624731063843f);
        meterFrame(false, false, acrossBins);
        meterFrame(false, false, acrossBins, 19, 11); // 复用相同分位时应按新的基级像素数更新范围。
    } else {
        meterFrame(false, false, glm::vec2(.11f, .83f)); // 显式请求采样直方图时仍以低配光栅测量全帧。
    }
    meterFrame(false, false);
}

} // 命名空间 compute_test 结束
