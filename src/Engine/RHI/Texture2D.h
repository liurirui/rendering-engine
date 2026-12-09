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
    D24_UNorm_S8_UInt
};

enum class TextureUsage : std::uint32_t {
    Sampled = 1u << 0,
    ColorAttachment = 1u << 1,
    DepthStencilAttachment = 1u << 2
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
    // Zero selects the full chain for a mipmapped sampler, otherwise one level.
    std::uint32_t mipLevels = 0;
    TextureFormat format = TextureFormat::RGBA8_UNorm;
    TextureUsage usage = TextureUsage::Sampled;
    SamplerInfo sampler;
    std::string debugName;
};

struct TextureUpload2D {
    const void* pixels = nullptr;
    std::size_t sizeBytes = 0;
    // Zero means tightly packed rows. Pixels are in the layout of the requested format.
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
    Present
};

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
