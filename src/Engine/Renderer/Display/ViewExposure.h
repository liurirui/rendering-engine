#pragma once

#include "LuminanceMeter.h"
#include <array>

NAMESPACE_START

struct AutoExposureOptions;

struct ExposureFrameOutput {
    RenderGraphResourceHandle state;
    LuminanceMeterPath meter = LuminanceMeterPath::Unavailable;
};

// 一个视口拥有两张 1×1 曝光历史。帧图只借用当前测光输出和一份已发布的历史。
class ViewExposure {
public:
    ViewExposure(RenderContext& context, ShaderLibrary& shaders);
    ExposureFrameOutput schedule(RenderGraph& graph, RenderGraphResourceHandle hdr, const AutoExposureOptions& options,
        float timeSeconds, bool continuous, float manualExposure);
    void finish(const RenderGraph& graph, const ExposureFrameOutput& output, float timeSeconds);

private:
    bool prepareTargets();

    RenderContext& context_;
    ShaderLibrary& shaders_;
    LuminanceMeter meter_;
    std::unique_ptr<Geometry> quad_;
    std::array<std::unique_ptr<RenderTarget>, 2> targets_;
    std::size_t writeSlot_ = 0;
    float previousTime_ = 0.f;
    bool validHistory_ = false;
};

NAMESPACE_END
