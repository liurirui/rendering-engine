#pragma once

#include "RenderItem.h"
#include <Base/Constants.h>
#include <cstddef>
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
    uint32_t opaqueItems = 0; // 包含先写入不透明颜色的天空背景。
    uint32_t transparentItems = 0;
    uint64_t visibleTriangles = 0;
    // 当前提交的对象、网格槽、贴图槽和缺失坐标集，供宿主诊断。
    std::vector<std::string> missingUVs;
};

using RenderOrder = std::vector<std::size_t>;

// 借用当前队列和某一阶段的顺序，供按相邻项合批的绘制代码使用。视图随队列更新，不能比队列或顺序表存活更久。
struct RenderItemView {
    const std::vector<RenderItem>& items;
    const RenderOrder& order;

    std::size_t size() const { return order.size(); }
    const RenderItem& operator[](std::size_t i) const { return items[order[i]]; }
};

class RenderQueue {
public:
    void clear();
    void sort();

    // 每个网格姿态只入队一次。各阶段独立排序，索引始终指向本队列的 items。
    std::vector<RenderItem> items;
    RenderOrder shadowOrder;
    // 仅降水且有植被时生成。未受风物体复用原项，受风物体另用静止姿态。
    RenderOrder shelterOrder;
    // 无限远背景保持提交顺序，只在前向阶段使用，不向表面阶段提供几何。
    RenderOrder skyboxOrder;
    RenderOrder opaqueOrder;
    RenderOrder transparentOrder;

    RenderItemView opaqueItems() const { return {items, opaqueOrder}; }
    RenderItemView transparentItems() const { return {items, transparentOrder}; }
    RenderItemView shadowCasters() const { return {items, shadowOrder}; }
    RenderItemView shelterCasters() const { return {items, shelterOrder.empty() ? shadowOrder : shelterOrder}; }

    RenderStats stats;
    bool enableInstancing = false;
    // 图执行期间独立累计绘制统计，宿主读取统计不必延长队列资源的生命周期。
    std::shared_ptr<RenderStats> executionStats;
};

NAMESPACE_END
