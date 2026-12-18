#include "RenderTargetPool.h"

#include <Base/Logger.h>
#include <algorithm>

NAMESPACE_START

RenderTargetPool::RenderTargetPool(RenderContext& renderContext)
    : renderContext_(renderContext) {
}

RenderTarget* RenderTargetPool::acquire(const RenderTargetDesc& desc) {
    // 与 RenderTarget 构造时的实际尺寸一致，否则最小化窗口可能每帧都新建一个 1 像素宽的目标。
    if (desc.width <= 0 || desc.height <= 0) {
        auto adjusted = desc;
        adjusted.width = (std::max)(1, desc.width);
        adjusted.height = (std::max)(1, desc.height);
        return acquire(adjusted);
    }
    ++stats_.acquireCount;
    for (Slot& slot : slots_) {
        if (slot.inUse || !IsRenderTargetAllocationCompatible(slot.target->desc(), desc)) continue;
        slot.target->updatePassDesc(desc);
        ++stats_.reuseCount;
        return borrow(slot);
    }

    auto target = std::make_unique<RenderTarget>(renderContext_, desc);
    if (!target->isValid()) return nullptr;
    slots_.push_back({std::move(target), EstimateRenderTargetBytes(desc)});
    ++stats_.createCount;
    stats_.totalTargets = slots_.size();
    stats_.estimatedBytes += slots_.back().bytes;
    Logger::Info("RenderTargetPool allocated transient target. name=" + desc.debugName +
        ", size=" + std::to_string(desc.width) + "x" + std::to_string(desc.height));
    return borrow(slots_.back());
}

// 分配兼容保证附件字节数不变。借还只更新当前槽的占用，空闲附件仍计入池总量。
RenderTarget* RenderTargetPool::borrow(Slot& slot) {
    slot.inUse = true;
    ++stats_.inUseTargets;
    stats_.estimatedInUseBytes += slot.bytes;
    stats_.peakEstimatedInUseBytes = (std::max)(stats_.peakEstimatedInUseBytes, stats_.estimatedInUseBytes);
    return slot.target.get();
}

void RenderTargetPool::release(RenderTarget* target) {
    if (!target) return;
    for (Slot& slot : slots_) {
        if (slot.target.get() == target) {
            if (!slot.inUse) return;
            slot.inUse = false;
            --stats_.inUseTargets;
            stats_.estimatedInUseBytes -= slot.bytes;
            return;
        }
    }
    Logger::Warn("RenderTargetPool ignored release for target it does not own.");
}

void RenderTargetPool::clear() {
    slots_.clear();
    stats_ = {};
}

NAMESPACE_END
