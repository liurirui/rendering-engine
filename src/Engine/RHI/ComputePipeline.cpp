#include "ComputePipeline.h"
#include "Geometry.h"
#include <algorithm>

NAMESPACE_START

bool validComputeBufferSlots(const ComputeCapabilities& capabilities, const std::vector<ComputeBufferSlot>& slots) {
    if (slots.size() > capabilities.maxStorageBuffersPerStage) return false;
    for (auto slot = slots.begin(); slot != slots.end(); ++slot) {
        if (slot->binding >= capabilities.maxStorageBufferBindings || !isStorageAccess(slot->access)) return false;
        if (std::any_of(slots.begin(), slot, [slot](const auto& other) { return other.binding == slot->binding; })) return false;
    }
    return true;
}

bool validComputeLocalSize(const ComputeWorkGroupLimits& limits, const std::array<std::uint32_t, 3>& localSize) {
    auto available = limits.maxInvocationsPerGroup;
    for (std::size_t axis = 0; axis < localSize.size(); ++axis) {
        const auto size = localSize[axis];
        if (!size || size > limits.maxGroupSize[axis] || size > available) return false;
        available /= size;
    }
    return true;
}

bool validComputeDispatch(const ComputeCapabilities& capabilities, const ComputePipelineLayout& layout,
    const std::vector<ComputeBufferBinding>& buffers, const std::array<std::uint32_t, 3>& groupCount) {
    if (buffers.size() != layout.storageBuffers.size() || capabilities.storageBufferOffsetAlignment == 0) return false;
    for (std::size_t axis = 0; axis < groupCount.size(); ++axis) {
        if (!groupCount[axis] || groupCount[axis] > capabilities.workGroups.maxGroupCount[axis]) return false;
    }
    for (auto buffer = buffers.begin(); buffer != buffers.end(); ++buffer) {
        if (!buffer->buffer || !hasUsage(buffer->buffer->desc().usage, BufferUsage::Storage) || !buffer->buffer->contains(buffer->range) ||
            buffer->range.byteSize > capabilities.maxStorageBufferRange ||
            buffer->range.offset % capabilities.storageBufferOffsetAlignment != 0) return false;
        const auto layoutSlot = std::find_if(layout.storageBuffers.begin(), layout.storageBuffers.end(), [buffer](const auto& slot) {
            return buffer->binding == slot.slot.binding;
        });
        if (layoutSlot == layout.storageBuffers.end() || buffer->range.byteSize < layoutSlot->minimumByteSize) return false;
        if (std::any_of(buffers.begin(), buffer, [buffer](const auto& other) { return buffer->binding == other.binding; })) return false;
    }
    return true;
}

bool validBufferTransition(const Buffer& buffer, BufferRange range, BufferAccess previous, BufferAccess next) {
    const auto& desc = buffer.desc();
    if (!buffer.contains(range) || !validBufferUsage(desc.usage)) return false;
    const auto allowed = [&desc](BufferAccess access) {
        return (hasUsage(desc.usage, BufferUsage::Storage) && isStorageAccess(access)) ||
            (hasUsage(desc.usage, BufferUsage::Indirect) && access == BufferAccess::IndirectRead) ||
            (desc.hostAccess == BufferHostAccess::Readback && access == BufferAccess::HostRead);
    };
    return (previous == BufferAccess::Undefined || allowed(previous)) && allowed(next);
}

bool validIndirectDrawBuffer(const Buffer& buffer, std::size_t offset) {
    static_assert(sizeof(DrawIndirectCommand) == 4 * sizeof(std::uint32_t));
    return hasUsage(buffer.desc().usage, BufferUsage::Indirect) && offset % sizeof(std::uint32_t) == 0 &&
        buffer.contains({offset, sizeof(DrawIndirectCommand)});
}

NAMESPACE_END
