#pragma once

#include "RenderGraph/RenderGraph.h"

namespace realtimerenderingengine {

// 候选项按后处理优先级由低到高排列，基础场景颜色排在首位。
using FrameColorCandidates = std::vector<RenderGraphResourceHandle>;

inline const Texture2D* resolveFrameColor(const RenderGraph& graph, const FrameColorCandidates& candidates) {
    for (auto candidate = candidates.rbegin(); candidate != candidates.rend(); ++candidate) {
        if (graph.wasWritten(*candidate)) return graph.getTexture(*candidate);
    }
    return nullptr;
}

inline const Texture2D* resolveSampledFrameColor(const RenderGraphPassInputs& inputs, const FrameColorCandidates& candidates) {
    for (auto candidate = candidates.rbegin(); candidate != candidates.rend(); ++candidate) {
        if (const auto* texture = inputs.sampledTexture(*candidate)) return texture;
    }
    return nullptr;
}

} // 命名空间 realtimerenderingengine 结束
