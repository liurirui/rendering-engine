#pragma once

#include <Renderer/RenderGraph/RenderGraph.h>

NAMESPACE_START

class ShaderLibrary;

enum class LuminanceMeterPath { Unavailable, Histogram, Raster };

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

private:
    bool prepareOutput(bool storage);
    LuminanceMeterResult scheduleHistogram(RenderGraph& graph, RenderGraphResourceHandle source, const TextureDesc& sourceDesc);
    LuminanceMeterResult scheduleRaster(RenderGraph& graph, RenderGraphResourceHandle source, const TextureDesc& sourceDesc);

    RenderContext& context_;
    ShaderLibrary& shaders_;
    std::unique_ptr<Geometry> quad_;
    std::unique_ptr<Buffer> histogram_;
    std::unique_ptr<Texture2D> output_;
    FrameBufferInfo outputFramebuffer_;
};

NAMESPACE_END
