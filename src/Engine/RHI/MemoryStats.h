#pragma once

#include <RHI/Texture2D.h>
#include <array>
#include <algorithm>

namespace realtimerenderingengine {

// 格式的逻辑存储步长。D24 按常见的 32 位槽估算，不包含驱动分块与对齐。
inline std::size_t texelStorageBytes(TextureFormat format) {
    switch (format) {
    case TextureFormat::R8_UNorm: return 1;
    case TextureFormat::RGBA32_Float: return 16;
    case TextureFormat::RGBA16_Float: return 8;
    case TextureFormat::RG16_Float:
    case TextureFormat::RGBA8_UNorm:
    case TextureFormat::RGBA8_SRGB:
    case TextureFormat::BGRA8_UNorm:
    case TextureFormat::BGRA8_SRGB:
    case TextureFormat::D24_UNorm:
    case TextureFormat::D24_UNorm_S8_UInt: return 4;
    default: return 0;
    }
}

// 输入为已创建的有效描述。立方体始终有六面，体纹理的深度则随 mip 缩小。
inline std::size_t textureStorageBytes(const TextureDesc& desc) {
    std::size_t texels = 0;
    for (unsigned level = 0; level < textureMipCount(desc); ++level) {
        const auto slices = desc.kind == TextureKind::Cube ? 6u : mipExtent(desc.depth, level);
        texels += std::size_t(mipExtent(desc.width, level)) * mipExtent(desc.height, level) * slices;
    }
    return texels * texelStorageBytes(desc.format) * desc.samples;
}

enum class StorageClass { Texture2D, Cube, Volume, Multisample, Vertex, Index, Buffer, Uniform, Count };

struct DeviceMemoryStats {
    std::array<std::size_t, static_cast<std::size_t>(StorageClass::Count)> bytes{};
    std::size_t current = 0, peak = 0;

    std::size_t get(StorageClass kind) const { return bytes[static_cast<std::size_t>(kind)]; }
};

// 设备线程独占。每份实际存储的所有者内嵌一份凭据，视图和共享引用不另计。
// 计数器随设备上下文存活，所有凭据须在其之前销毁。
class StorageCharge {
public:
    StorageCharge() = default;
    StorageCharge(const StorageCharge&) = delete;
    StorageCharge& operator=(const StorageCharge&) = delete;
    ~StorageCharge() { release(); }

    void assign(DeviceMemoryStats& stats, StorageClass kind, std::size_t bytes) {
        release();
        stats_ = &stats;
        kind_ = kind;
        bytes_ = bytes;
        stats.bytes[static_cast<std::size_t>(kind)] += bytes;
        stats.current += bytes;
        stats.peak = (std::max)(stats.peak, stats.current);
    }

private:
    void release() {
        if (!stats_) return;
        stats_->bytes[static_cast<std::size_t>(kind_)] -= bytes_;
        stats_->current -= bytes_;
    }
    DeviceMemoryStats* stats_ = nullptr;
    StorageClass kind_{};
    std::size_t bytes_ = 0;
};

}
