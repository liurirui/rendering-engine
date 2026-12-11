#pragma once

#include "compute_buffer_fixture.h"
#include <Engine/Renderer/Display/LuminanceMeter.h>
#include <Engine/Renderer/RenderTargetPool.h>
#include <cmath>

namespace compute_test {

template<class BeginFrame, class SubmitFrame, class ReadPixel>
void verifyLuminanceMeter(RenderContext& context, const char* backend, bool verifyHistogram, BeginFrame beginFrame,
    SubmitFrame submitFrame, ReadPixel readPixel) {
    ShaderLibrary shaders(context);
    shaders.setRootPath(".");
    LuminanceMeter meter(context, shaders);
    RenderTargetPool targets(context);
    constexpr std::uint32_t width = 17, height = 13;
    constexpr float binWidth = (LuminanceMeter::maxLogLuminance - LuminanceMeter::minLogLuminance) / LuminanceMeter::binCount;
    const auto meterFrame = [&](bool useStorage, bool uniformScene) {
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

        TextureDesc desc;
        desc.debugName = "tests/luminance-input";
        desc.width = width;
        desc.height = height;
        desc.format = TextureFormat::RGBA32_Float;
        desc.usage = useStorage ? TextureUsage::Sampled | TextureUsage::Storage : TextureUsage::Sampled;
        const TextureUpload2D upload{pixels.data(), pixels.size() * sizeof(glm::vec4)};
        const auto input = context.createTexture(desc, &upload);
        require(input != nullptr, "luminance input texture allocation failed");
        RenderGraph graph(&targets);
        const auto source = graph.importTexture("luminance HDR", *input, true);
        beginFrame();
        const auto result = meter.schedule(graph, source);
        const auto expectedPath = useStorage ? LuminanceMeterPath::Histogram : LuminanceMeterPath::Raster;
        require(result.path == expectedPath && result.measurement.isValid(), "unexpected luminance pipeline or fallback");
        const auto exportHandle = graph.exportTexture("exposure measurement", {result.measurement});
        const BufferRange histogramRange{0, sizeof(expectedBins)};
        if (useStorage) {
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

        if (useStorage) {
            std::array<std::uint32_t, LuminanceMeter::binCount> counts{};
            require(context.readBuffer(*result.histogramBuffer, histogramRange, counts.data()) && counts == expectedBins,
                "histogram buckets differ from CPU counts or retained a previous frame");
        }
        const auto measured = readPixel(*measurement, 0, 0);
        const auto expectedMean = static_cast<float>(logSum / (width * height));
        const auto expectedExposure = LuminanceMeter::middleGray / std::exp2(expectedMean);
        require(std::abs(measured.r - expectedMean) < .0002f && measured.g == width * height &&
            std::abs(measured.b - expectedExposure) < .0002f && measured.a == 1.f,
            "GPU log luminance, sample count, or instantaneous exposure differs from the CPU result");
        std::cout << backend << (useStorage ? " histogram" : " raster luminance") << ": " << measured.g
            << " pixels, meanLog=" << measured.r << ", exposure=" << measured.b;
        if (useStorage) {
            std::cout << ", buckets";
            for (const auto bucket : buckets) std::cout << ' ' << bucket << '=' << expectedBins[bucket];
        }
        std::cout << '\n';
    };

    if (verifyHistogram) {
        meterFrame(true, false);
        meterFrame(true, true); // 复用直方图，第二帧只写一个桶，其余桶应已清零。
    }
    meterFrame(false, false);
}

} // 命名空间 compute_test 结束
