#include "RenderTargetPool.h"

#include <Base/Logger.h>
#include <algorithm>

NAMESPACE_START

RenderTargetPool::RenderTargetPool(RenderContext& renderContext)
    : renderContext_(renderContext) {
}

RenderTarget* RenderTargetPool::acquire(const RenderTargetDesc& desc) {
    ++stats_.acquireCount;
    for (Slot& slot : slots_) {
        if (!slot.inUse && IsRenderTargetAllocationCompatible(slot.allocationDesc, desc)) {
            slot.inUse = true;
            slot.target->updatePassDesc(desc);
            slot.allocationDesc = desc;
            ++stats_.reuseCount;
            refreshStats();
            return slot.target.get();
        }
    }

    Slot slot;
    slot.allocationDesc = desc;
    slot.target.reset(new RenderTarget(renderContext_, desc));
    if (!slot.target->isValid()) return nullptr;
    slot.inUse = true;
    RenderTarget* result = slot.target.get();
    slots_.emplace_back(std::move(slot));
    ++stats_.createCount;
    refreshStats();
    Logger::Info("RenderTargetPool allocated transient target. name=" + desc.debugName +
        ", size=" + std::to_string(desc.width) + "x" + std::to_string(desc.height));
    return result;
}

void RenderTargetPool::release(RenderTarget* target) {
    if (!target) return;
    for (Slot& slot : slots_) {
        if (slot.target.get() == target) {
            slot.inUse = false;
            refreshStats();
            return;
        }
    }
    Logger::Warn("RenderTargetPool ignored release for target it does not own.");
}

void RenderTargetPool::clear() {
    slots_.clear();
    stats_ = {};
}

void RenderTargetPool::refreshStats() {
    stats_.totalTargets = slots_.size();
    stats_.inUseTargets = 0;
    stats_.estimatedBytes = 0;
    stats_.estimatedInUseBytes = 0;
    for (const Slot& slot : slots_) {
        const auto bytes = EstimateRenderTargetBytes(slot.allocationDesc);
        stats_.estimatedBytes += bytes;
        if (slot.inUse) {
            ++stats_.inUseTargets;
            stats_.estimatedInUseBytes += bytes;
        }
    }
    stats_.peakEstimatedInUseBytes = (std::max)(stats_.peakEstimatedInUseBytes, stats_.estimatedInUseBytes);
}

NAMESPACE_END
