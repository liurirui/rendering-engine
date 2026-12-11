#pragma once

#include <Base/Constants.h>
#include <glm/vec4.hpp>
#include <cstddef>
#include <cstdint>
#include <string>

NAMESPACE_START

enum class TextureFormat {
    RGBA8_UNorm,
    RGBA8_SRGB,
    BGRA8_UNorm,
    BGRA8_SRGB,
    RG16_Float,
    RGBA16_Float,
    RGBA32_Float,
    D24_UNorm,
    D24_UNorm_S8_UInt,
    R8_UNorm
};

enum class TextureUsage : std::uint32_t {
    Sampled = 1u << 0,
    ColorAttachment = 1u << 1,
    DepthStencilAttachment = 1u << 2,
    ResolveSource = 1u << 3,
    ResolveDestination = 1u << 4,
    Storage = 1u << 5,
    TransferDestination = 1u << 6
};

inline TextureUsage operator|(TextureUsage lhs, TextureUsage rhs) {
    return static_cast<TextureUsage>(static_cast<std::uint32_t>(lhs) | static_cast<std::uint32_t>(rhs));
}

inline bool hasUsage(TextureUsage usage, TextureUsage flag) {
    return (static_cast<std::uint32_t>(usage) & static_cast<std::uint32_t>(flag)) != 0;
}

enum class TexelFilter { Nearest, Linear };
enum class MipmapMode { None, Nearest, Linear };
enum class SamplerAddressMode { Repeat, MirroredRepeat, ClampToEdge, ClampToBorder };
enum class TextureKind { TwoD, Cube };

struct SamplerInfo {
    TexelFilter minFilter = TexelFilter::Linear;
    TexelFilter magFilter = TexelFilter::Linear;
    MipmapMode mipmapMode = MipmapMode::None;
    SamplerAddressMode addressMode = SamplerAddressMode::Repeat;
    glm::vec4 borderColor{1.0f};

    bool operator==(const SamplerInfo& rhs) const {
        return minFilter == rhs.minFilter && magFilter == rhs.magFilter &&
            mipmapMode == rhs.mipmapMode && addressMode == rhs.addressMode &&
            (addressMode != SamplerAddressMode::ClampToBorder || borderColor == rhs.borderColor);
    }
    bool operator!=(const SamplerInfo& rhs) const { return !(*this == rhs); }
};

struct TextureDesc {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    TextureKind kind = TextureKind::TwoD;
    // 传零时，使用 mip 采样的采样器选择完整层级链，其余只选一层。
    std::uint32_t mipLevels = 0;
    TextureFormat format = TextureFormat::RGBA8_UNorm;
    TextureUsage usage = TextureUsage::Sampled;
    SamplerInfo sampler;
    std::string debugName;
    std::uint32_t samples = 1;
};

struct TextureUpload2D {
    const void* pixels = nullptr;
    std::size_t sizeBytes = 0;
    // 零表示各行紧密排列。像素布局由请求的格式决定。
    std::size_t rowPitchBytes = 0;
};

struct TextureSubresource {
    std::uint32_t mipLevel = 0;
    std::uint32_t layer = 0;
};

struct TextureSubresourceRange {
    std::uint32_t firstMip = 0;
    std::uint32_t mipCount = 0;
    std::uint32_t firstLayer = 0;
    std::uint32_t layerCount = 0;
};

enum class TextureAccess {
    Undefined,
    ColorAttachment,
    DepthAttachment,
    ShaderSample,
    Present,
    ResolveSource,
    ResolveDestination,
    StorageRead,
    StorageWrite,
    StorageReadWrite,
    // 阶段覆盖声明范围，也可读取本阶段已经写入的内容。阶段开始时内容可未定义。
    StorageOverwrite,
    // 覆盖阶段还会将同一图像作为传输目标清除，布局继续使用 GENERAL。
    StorageOverwriteWithClear
};

inline bool overwritesStorage(TextureAccess access) {
    return access == TextureAccess::StorageOverwrite || access == TextureAccess::StorageOverwriteWithClear;
}

inline bool isStorageAccess(TextureAccess access) {
    return access == TextureAccess::StorageRead || access == TextureAccess::StorageWrite ||
        access == TextureAccess::StorageReadWrite || overwritesStorage(access);
}

inline bool writesStorage(TextureAccess access) {
    return access == TextureAccess::StorageWrite || access == TextureAccess::StorageReadWrite || overwritesStorage(access);
}

inline bool storageImageFormat(TextureFormat format) {
    return format == TextureFormat::RGBA8_UNorm || format == TextureFormat::RGBA16_Float || format == TextureFormat::RGBA32_Float;
}

inline bool validStorageImageDesc(const TextureDesc& desc) {
    return hasUsage(desc.usage, TextureUsage::Storage) && desc.kind == TextureKind::TwoD && desc.samples == 1 &&
        storageImageFormat(desc.format);
}

inline std::uint32_t mipExtent(std::uint32_t extent, std::uint32_t level) {
    return level >= 32 || (extent >> level) == 0 ? 1u : extent >> level;
}

inline std::uint32_t textureMipCount(const TextureDesc& desc) {
    if (desc.mipLevels) return desc.mipLevels;
    if (desc.sampler.mipmapMode == MipmapMode::None) return 1;
    auto extent = desc.width > desc.height ? desc.width : desc.height;
    std::uint32_t count = 1;
    while (extent >>= 1) ++count;
    return count;
}

inline bool validAttachmentSamples(std::uint32_t samples) {
    return samples == 1 || samples == 2 || samples == 4;
}

inline bool isLinearColorFormat(TextureFormat format) {
    switch (format) {
    case TextureFormat::R8_UNorm:
    case TextureFormat::RGBA8_UNorm:
    case TextureFormat::BGRA8_UNorm:
    case TextureFormat::RG16_Float:
    case TextureFormat::RGBA16_Float:
    case TextureFormat::RGBA32_Float:
        return true;
    default:
        return false;
    }
}

inline bool validTextureSamples(const TextureDesc& desc, bool hasUpload) {
    const bool src = hasUsage(desc.usage, TextureUsage::ResolveSource);
    const bool dst = hasUsage(desc.usage, TextureUsage::ResolveDestination);
    const bool color = hasUsage(desc.usage, TextureUsage::ColorAttachment);
    if (!validAttachmentSamples(desc.samples) || ((src || dst) && !isLinearColorFormat(desc.format))) return false;
    if (desc.samples == 1 && !dst) return !src;
    if (desc.kind != TextureKind::TwoD || textureMipCount(desc) != 1 || hasUpload) return false;
    if (desc.samples == 1) return color && !src;
    return !dst && (!src || color) && !hasUsage(desc.usage, TextureUsage::Sampled) &&
        (color || hasUsage(desc.usage, TextureUsage::DepthStencilAttachment));
}

class Texture2D {
public:
    virtual ~Texture2D() = default;
    Texture2D(const Texture2D&) = delete;
    Texture2D& operator=(const Texture2D&) = delete;

    const TextureDesc& desc() const { return desc_; }
    std::uint32_t width() const { return desc_.width; }
    std::uint32_t height() const { return desc_.height; }

protected:
    explicit Texture2D(const TextureDesc& desc) : desc_(desc) {}
    TextureDesc desc_;
};

NAMESPACE_END
