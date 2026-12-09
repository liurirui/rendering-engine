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
