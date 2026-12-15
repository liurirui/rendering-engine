#pragma once

#include "RenderItem.h"
#include <Base/Constants.h>
#include <cstdint>
#include <vector>
#include <string>

NAMESPACE_START

// 按阶段累计。多个阴影视图或表面阶段会重复计入同一物体。
struct InstancingStats {
    std::uint32_t draws = 0;     // 实例化绘制调用数。
    std::uint32_t instances = 0; // 上述调用覆盖的队列项数。
    std::uint32_t singles = 0;   // 逐项提交的队列项数，变形项内部可能拆批。
};

struct RenderStats {
    InstancingStats opaqueInstancing, shadowInstancing, surfaceInstancing;
    uint32_t submittedItems = 0;
    uint32_t visibleItems = 0;
    uint32_t culledItems = 0;
    uint32_t invalidBoundsItems = 0;
    uint32_t shadowItems = 0;
    uint32_t opaqueItems = 0;
    uint32_t transparentItems = 0;
    uint64_t visibleTriangles = 0;
    // 当前提交的对象、网格槽、贴图槽和缺失坐标集，供宿主诊断。
    std::vector<std::string> missingUVs;
};

class RenderQueue {
public:
    void clear();
    void sort();

    std::vector<RenderItem> shadowCasters;
    std::vector<RenderItem> opaqueItems;
    std::vector<RenderItem> transparentItems;
    RenderStats stats;
    bool enableInstancing = false;
    // 图执行期间独立累计绘制统计，宿主读取统计不必延长队列资源的生命周期。
    std::shared_ptr<RenderStats> executionStats;
};

NAMESPACE_END
