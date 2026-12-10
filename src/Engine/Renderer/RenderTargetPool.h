#pragma once

#include "RenderTarget.h"
#include <cstddef>
#include <memory>
#include <vector>

NAMESPACE_START

// 仅缓存临时 RenderTarget 的 GPU attachment。RenderGraph 是唯一的 lease 调用方；
// 长期资产和外部导入的 FBO 不进入池，防止所有权混淆。
class RenderTargetPool final {
public:
    struct Stats {
        size_t totalTargets = 0;
        size_t inUseTargets = 0;
        size_t acquireCount = 0;
        size_t reuseCount = 0;
        size_t createCount = 0;
        // Attachment storage estimates. The pool retains idle targets until clear().
        size_t estimatedBytes = 0;
        size_t estimatedInUseBytes = 0;
        size_t peakEstimatedInUseBytes = 0; // Maximum simultaneous leases in bytes since clear().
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
        RenderTargetDesc allocationDesc;
        bool inUse = false;
    };

    void refreshStats();

    RenderContext& renderContext_;
    std::vector<Slot> slots_;
    Stats stats_;
};

NAMESPACE_END
