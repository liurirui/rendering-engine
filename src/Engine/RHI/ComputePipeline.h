#pragma once

#include <Base/Constants.h>
#include "Texture2D.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

NAMESPACE_START

enum class BufferUsage : std::uint32_t { Storage = 1u, Indirect = 2u };
enum class BufferHostAccess { None, Readback };
enum class BufferAccess { Undefined, StorageRead, StorageWrite, StorageReadWrite, HostRead, IndirectRead, FragmentStorageRead };

constexpr BufferUsage operator|(BufferUsage left, BufferUsage right) {
    return static_cast<BufferUsage>(static_cast<std::uint32_t>(left) | static_cast<std::uint32_t>(right));
}

constexpr bool hasUsage(BufferUsage usage, BufferUsage required) {
    return (static_cast<std::uint32_t>(usage) & static_cast<std::uint32_t>(required)) == static_cast<std::uint32_t>(required);
}

constexpr bool validBufferUsage(BufferUsage usage) {
    return usage == BufferUsage::Storage || usage == BufferUsage::Indirect || usage == (BufferUsage::Storage | BufferUsage::Indirect);
}

struct BufferDesc {
    std::size_t byteSize = 0;
    BufferUsage usage = BufferUsage::Storage;
    BufferHostAccess hostAccess = BufferHostAccess::None;
    std::string debugName;
};

// 范围按字节计。绑定和传输时必须给出非零长度。
struct BufferRange {
    std::size_t offset = 0;
    std::size_t byteSize = 0;
};

class Buffer {
public:
    virtual ~Buffer() = default;
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    const BufferDesc& desc() const { return desc_; }

    bool contains(BufferRange range) const {
        return range.byteSize != 0 && range.offset <= desc_.byteSize && range.byteSize <= desc_.byteSize - range.offset;
    }

protected:
    explicit Buffer(BufferDesc desc) : desc_(std::move(desc)) {}

private:
    BufferDesc desc_;
};

struct ComputeWorkGroupLimits {
    std::array<std::uint32_t, 3> maxGroupCount{}; // 单次调度在各轴上的工作组数。
    std::array<std::uint32_t, 3> maxGroupSize{};  // 每个工作组在各轴上的局部调用数。
    std::uint32_t maxInvocationsPerGroup = 0;     // 各轴局部尺寸乘积的上限。
};

struct ComputeCapabilities {
    ComputeWorkGroupLimits workGroups;
    std::uint32_t maxStorageBufferBindings = 0;
    std::uint32_t maxStorageBuffersPerStage = 0;
    std::uint64_t maxStorageBufferRange = 0;
    std::uint64_t storageBufferOffsetAlignment = 1;
    std::uint32_t maxStorageImageBindings = 0;
    std::uint32_t maxStorageImagesPerStage = 0;
    std::uint32_t maxResourcesPerStage = 0;
    std::uint32_t maxSampledTextureBindings = 0;
    std::uint32_t maxSampledTexturesPerStage = 0;
};

struct ComputeBufferSlot {
    std::uint32_t binding = 0;
    // 与 GLSL 声明相同。OpenGL 链接反射只能核对绑定与资源类型，访问约定由调用方提供。
    BufferAccess access = BufferAccess::StorageReadWrite;
};

struct ComputeStorageImageSlot {
    std::uint32_t binding = 0;
    // 与 GLSL 的格式及读写限定保持一致。OpenGL 链接反射只核对图像类型和绑定。
    TextureFormat format = TextureFormat::RGBA32_Float;
    TextureAccess access = TextureAccess::StorageReadWrite;
    TextureKind kind = TextureKind::TwoD;
};

struct ComputePipelineDesc {
    std::string debugName;
    std::string source;
    std::vector<ComputeBufferSlot> storageBuffers;
    std::vector<ComputeStorageImageSlot> storageImages;
    // 单采样、浮点读取的 sampler2D。槽号与 GLSL layout(binding) 一致。
    std::vector<std::uint32_t> sampledTextureSlots;
};

struct ComputePipelineLayout {
    struct StorageBuffer {
        ComputeBufferSlot slot;
        std::size_t minimumByteSize = 0; // 由链接程序反射得到的最小绑定范围。
    };
    std::array<std::uint32_t, 3> localSize{};
    std::vector<StorageBuffer> storageBuffers;
    std::vector<ComputeStorageImageSlot> storageImages;
    std::vector<std::uint32_t> sampledTextureSlots;
};

class ComputePipeline {
public:
    virtual ~ComputePipeline() = default;
    ComputePipeline(const ComputePipeline&) = delete;
    ComputePipeline& operator=(const ComputePipeline&) = delete;
    const ComputePipelineLayout& layout() const { return layout_; }

protected:
    explicit ComputePipeline(ComputePipelineLayout layout) : layout_(std::move(layout)) {}

private:
    ComputePipelineLayout layout_;
};

struct ComputeBufferBinding {
    std::uint32_t binding = 0;
    const Buffer* buffer = nullptr;
    BufferRange range;
};
using StorageBufferBinding = ComputeBufferBinding;

struct ComputeImageBinding {
    std::uint32_t binding = 0;
    const Texture2D* texture = nullptr;
    TextureSubresource subresource;
};

struct ComputeSampledTextureBinding {
    std::uint32_t binding = 0;
    const Texture2D* texture = nullptr;
};

inline bool isStorageAccess(BufferAccess access) {
    return access == BufferAccess::StorageRead || access == BufferAccess::StorageWrite ||
        access == BufferAccess::StorageReadWrite;
}

inline bool writesStorage(BufferAccess access) {
    return access == BufferAccess::StorageWrite || access == BufferAccess::StorageReadWrite;
}

bool validComputeSlots(const ComputeCapabilities& capabilities, const ComputePipelineDesc& desc);
bool validComputeLocalSize(const ComputeWorkGroupLimits& limits, const std::array<std::uint32_t, 3>& localSize);
bool validComputeDispatch(const ComputeCapabilities& capabilities, const ComputePipelineLayout& layout,
    const std::vector<ComputeBufferBinding>& buffers, const std::array<std::uint32_t, 3>& groupCount,
    const std::vector<ComputeImageBinding>& images, const std::vector<ComputeSampledTextureBinding>& sampledTextures = {});
bool validBufferTransition(const Buffer& buffer, BufferRange range, BufferAccess previous, BufferAccess next);
bool validStorageBufferBindings(const ComputeCapabilities& capabilities, const std::vector<StorageBufferBinding>& buffers);
bool validIndirectDrawBuffer(const Buffer& buffer, std::size_t offset);

NAMESPACE_END
