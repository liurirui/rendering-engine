#pragma once

#include <Renderer/RenderGraph/RenderGraph.h>
#include <glm/vec2.hpp>

NAMESPACE_START

class ShaderLibrary;

enum class LuminanceMeterPath { Unavailable, Histogram, Raster };
enum class LuminanceHistogramInput { Storage, Sampled };

struct LuminanceMeterOptions {
    LuminanceHistogramInput histogramInput = LuminanceHistogramInput::Storage;
    glm::vec2 includedPercentiles{0.f, 1.f}; // 保留范围 [低端百分位, 高端百分位]。光栅路径测全帧均值。
};

struct LuminanceMeterResult {
    LuminanceMeterPath path = LuminanceMeterPath::Unavailable;
    // 1×1 RGBA32F，依次保存 log2 亮度均值、有效像素数、瞬时目标曝光、有效标志。
    RenderGraphResourceHandle measurement;
    RenderGraphResourceHandle histogram;
    // 可为本次提交追加 HostRead 并同步检查直方图，借用有效期由 LuminanceMeter 管理。
    const Buffer* histogramBuffer = nullptr;
};

class LuminanceMeter final {
public:
    static constexpr std::uint32_t binCount = 32;
    static constexpr float minLogLuminance = -12.f;
    static constexpr float maxLogLuminance = 4.f;
    static constexpr float middleGray = .18f;

    LuminanceMeter(RenderContext& context, ShaderLibrary& shaders) : context_(context), shaders_(shaders) {}

    // 每个视图持有独立实例。source 指向图中的线性 HDR 纹理，当前图须执行完再复用此实例。
    // 光栅路径使用图的 RenderTargetPool 借用逐级降采样目标。
    LuminanceMeterResult schedule(RenderGraph& graph, RenderGraphResourceHandle source);
    LuminanceMeterResult schedule(RenderGraph& graph, RenderGraphResourceHandle source, const LuminanceMeterOptions& options);

private:
    bool prepareOutput(bool storage);
    LuminanceMeterResult scheduleHistogram(RenderGraph& graph, RenderGraphResourceHandle source, const TextureDesc& sourceDesc,
        const LuminanceMeterOptions& options);
    LuminanceMeterResult scheduleRaster(RenderGraph& graph, RenderGraphResourceHandle source, const TextureDesc& sourceDesc);

    RenderContext& context_;
    ShaderLibrary& shaders_;
    std::unique_ptr<Geometry> quad_;
    std::unique_ptr<Buffer> histogram_;
    std::unique_ptr<Buffer> percentileBuffer_;
    glm::vec2 percentileRange_{0.f, 1.f};
    std::uint32_t percentilePixels_ = 0;
    std::unique_ptr<Texture2D> output_;
    FrameBufferInfo outputFramebuffer_;
};

NAMESPACE_END
