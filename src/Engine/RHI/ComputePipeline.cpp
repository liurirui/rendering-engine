#include "ComputePipeline.h"
#include "Geometry.h"
#include <algorithm>

NAMESPACE_START

namespace {
bool validComputeBufferSlots(const ComputeCapabilities& capabilities, const std::vector<ComputeBufferSlot>& slots) {
    if (slots.size() > capabilities.maxStorageBuffersPerStage) return false;
    for (auto slot = slots.begin(); slot != slots.end(); ++slot) {
        if (slot->binding >= capabilities.maxStorageBufferBindings || !isStorageAccess(slot->access)) return false;
        if (std::any_of(slots.begin(), slot, [slot](const auto& other) { return other.binding == slot->binding; })) return false;
    }
    return true;
}
}

bool validComputeSlots(const ComputeCapabilities& capabilities, const ComputePipelineDesc& desc) {
    if (!validComputeBufferSlots(capabilities, desc.storageBuffers) || desc.storageImages.size() > capabilities.maxStorageImagesPerStage ||
        desc.sampledTextureSlots.size() > capabilities.maxSampledTexturesPerStage ||
        desc.storageBuffers.size() + desc.storageImages.size() > capabilities.maxResourcesPerStage) return false;
    for (auto slot = desc.storageImages.begin(); slot != desc.storageImages.end(); ++slot) {
        const auto sameBinding = [slot](const auto& other) { return other.binding == slot->binding; };
        if (slot->binding >= capabilities.maxStorageImageBindings || !storageImageFormat(slot->format) || !isStorageAccess(slot->access) ||
            (slot->kind != TextureKind::TwoD && slot->kind != TextureKind::ThreeD) ||
            overwritesStorage(slot->access) ||
            std::any_of(desc.storageImages.begin(), slot, sameBinding) ||
            std::any_of(desc.storageBuffers.begin(), desc.storageBuffers.end(), sameBinding)) return false;
    }
    for (auto slot = desc.sampledTextureSlots.begin(); slot != desc.sampledTextureSlots.end(); ++slot) {
        const auto sameBinding = [slot](const auto& other) { return other.binding == *slot; };
        if (*slot >= capabilities.maxSampledTextureBindings ||
            std::find(desc.sampledTextureSlots.begin(), slot, *slot) != slot ||
            std::any_of(desc.storageImages.begin(), desc.storageImages.end(), sameBinding) ||
            std::any_of(desc.storageBuffers.begin(), desc.storageBuffers.end(), sameBinding)) return false;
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
    const std::vector<ComputeBufferBinding>& buffers, const std::array<std::uint32_t, 3>& groupCount,
    const std::vector<ComputeImageBinding>& images, const std::vector<ComputeSampledTextureBinding>& sampledTextures) {
    if (buffers.size() != layout.storageBuffers.size() || images.size() != layout.storageImages.size() ||
        sampledTextures.size() != layout.sampledTextureSlots.size() || !validStorageBufferBindings(capabilities, buffers)) return false;
    for (std::size_t axis = 0; axis < groupCount.size(); ++axis) {
        if (!groupCount[axis] || groupCount[axis] > capabilities.workGroups.maxGroupCount[axis]) return false;
    }
    for (auto buffer = buffers.begin(); buffer != buffers.end(); ++buffer) {
        const auto layoutSlot = std::find_if(layout.storageBuffers.begin(), layout.storageBuffers.end(), [buffer](const auto& slot) {
            return buffer->binding == slot.slot.binding;
        });
        if (layoutSlot == layout.storageBuffers.end() || buffer->range.byteSize < layoutSlot->minimumByteSize) return false;
    }
    for (auto image = images.begin(); image != images.end(); ++image) {
        if (!image->texture) return false;
        const auto& desc = image->texture->desc();
        const auto sameBinding = [image](const auto& other) { return other.binding == image->binding; };
        const auto slot = std::find_if(layout.storageImages.begin(), layout.storageImages.end(), sameBinding);
        if (slot == layout.storageImages.end() || !validStorageImageDesc(desc) || desc.format != slot->format || desc.kind != slot->kind ||
            image->subresource.layer != 0 ||
            image->subresource.mipLevel >= textureMipCount(desc) || std::any_of(images.begin(), image, sameBinding)) return false;
    }
    for (auto sample = sampledTextures.begin(); sample != sampledTextures.end(); ++sample) {
        if (!sample->texture) return false;
        const auto& desc = sample->texture->desc();
        if (desc.kind != TextureKind::TwoD || desc.samples != 1 || !textureSupportsAccess(desc, TextureAccess::ShaderSample) ||
            std::find(layout.sampledTextureSlots.begin(), layout.sampledTextureSlots.end(), sample->binding) == layout.sampledTextureSlots.end() ||
            std::any_of(sampledTextures.begin(), sample, [sample](const auto& other) { return other.binding == sample->binding; }) ||
            std::any_of(images.begin(), images.end(), [sample](const auto& image) { return image.texture == sample->texture; })) return false;
    }
    return true;
}

bool validStorageBufferBindings(const ComputeCapabilities& capabilities, const std::vector<StorageBufferBinding>& buffers) {
    if (!capabilities.storageBufferOffsetAlignment) return false;
    for (auto buffer = buffers.begin(); buffer != buffers.end(); ++buffer) {
        if (!buffer->buffer || !hasUsage(buffer->buffer->desc().usage, BufferUsage::Storage) ||
            !buffer->buffer->contains(buffer->range) || buffer->binding >= capabilities.maxStorageBufferBindings ||
            buffer->range.byteSize > capabilities.maxStorageBufferRange ||
            buffer->range.offset % capabilities.storageBufferOffsetAlignment != 0 ||
            std::any_of(buffers.begin(), buffer, [buffer](const auto& other) { return buffer->binding == other.binding; })) return false;
    }
    return true;
}

bool validBufferTransition(const Buffer& buffer, BufferRange range, BufferAccess previous, BufferAccess next) {
    const auto& desc = buffer.desc();
    if (!buffer.contains(range) || !validBufferUsage(desc.usage)) return false;
    const auto allowed = [&desc](BufferAccess access) {
        return (hasUsage(desc.usage, BufferUsage::Storage) && (isStorageAccess(access) || access == BufferAccess::FragmentStorageRead)) ||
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
