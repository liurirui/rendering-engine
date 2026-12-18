#pragma once

#include "RenderTarget.h"
#include <cstddef>
#include <memory>
#include <vector>

NAMESPACE_START

// 仅缓存 RenderGraph 借用的临时附件。池拥有目标，使用方不得调整其尺寸。
// 长期资产和外部导入的 FBO 不进入池。
class RenderTargetPool final {
public:
    struct Stats {
        size_t totalTargets = 0;
        size_t inUseTargets = 0;
        size_t acquireCount = 0;
        size_t reuseCount = 0;
        size_t createCount = 0;
        // 附件存储量的估算值。空闲目标保留在池中，直到调用 clear()。
        size_t estimatedBytes = 0;
        size_t estimatedInUseBytes = 0;
        size_t peakEstimatedInUseBytes = 0; // 自上次 clear() 以来同时借出的最大字节数。
    };

    explicit RenderTargetPool(RenderContext& renderContext);
    ~RenderTargetPool() = default;

    RenderTarget* acquire(const RenderTargetDesc& desc);
    void release(RenderTarget* target);
    void clear();
    const Stats& stats() const { return stats_; }

private:
    struct Slot {
        std::unique_ptr<RenderTarget> target;
        size_t bytes = 0;
        bool inUse = false;
    };

    RenderTarget* borrow(Slot& slot);

    RenderContext& renderContext_;
    std::vector<Slot> slots_;
    Stats stats_;
};

NAMESPACE_END
