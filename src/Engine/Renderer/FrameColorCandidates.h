#pragma once

#include "RenderGraph/RenderGraph.h"

namespace realtimerenderingengine {

// Add candidates from the base scene color to the highest-priority post effect.
using FrameColorCandidates = std::vector<RenderGraphResourceHandle>;

inline const Texture2D* resolveFrameColor(const RenderGraph& graph, const FrameColorCandidates& candidates) {
    for (auto candidate = candidates.rbegin(); candidate != candidates.rend(); ++candidate) {
        if (graph.wasWritten(*candidate)) return graph.getTexture(*candidate);
    }
    return nullptr;
}

} // namespace realtimerenderingengine
