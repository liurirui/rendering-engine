#pragma once

#include "RenderGraph/RenderGraph.h"
#include <algorithm>

namespace realtimerenderingengine {

// 候选项按后处理优先级由低到高排列，基础场景颜色排在首位。
using FrameColorCandidates = std::vector<RenderGraphResourceHandle>;

struct SampledFrameColor {
    RenderGraphResourceHandle handle;
    const Texture2D* texture = nullptr;
};

inline SampledFrameColor selectSampledFrameColor(const RenderGraphPassInputs& inputs, const FrameColorCandidates& candidates) {
    for (auto candidate = candidates.rbegin(); candidate != candidates.rend(); ++candidate) {
        if (const auto* texture = inputs.sampledTexture(*candidate)) return {*candidate, texture};
    }
    return {};
}

inline const Texture2D* resolveSampledFrameColor(const RenderGraphPassInputs& inputs, const FrameColorCandidates& candidates) {
    return selectSampledFrameColor(inputs, candidates).texture;
}

// 仅在当前场景帧图的录制及执行期间有效。未标记的颜色以抖动后的场景网格为基准。
class FrameColorCoordinates {
public:
    void markStable(RenderGraphResourceHandle color) { stableColors_.push_back(color); }
    bool isStable(RenderGraphResourceHandle color) const {
        return std::find(stableColors_.begin(), stableColors_.end(), color) != stableColors_.end();
    }
    void inherit(RenderGraphResourceHandle color, RenderGraphResourceHandle source) {
        if (isStable(source)) markStable(color);
    }
private:
    FrameColorCandidates stableColors_;
};

} // 命名空间 realtimerenderingengine 结束
