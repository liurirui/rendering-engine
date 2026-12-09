#include "OpenGLRenderContext.h"
#include "OpenGLErrors.h"

#include <Base/Logger.h>
#include <glad.h>
#include <cstring>
#include <limits>
#include <vector>

NAMESPACE_START

class OpenGLRenderContext::Texture final : public Texture2D {
public:
    ~Texture() override;

private:
    friend class OpenGLRenderContext;
    Texture(const OpenGLRenderContext& owner, const TextureDesc& desc);
    bool initialize(const TextureUpload2D* initialData);

    const OpenGLRenderContext& owner_;
    unsigned int name_ = 0;
};

namespace {
struct FormatInfo {
    GLint storage;
    GLenum components;
    GLenum type;
    std::size_t bytesPerPixel;
};

FormatInfo formatInfo(TextureFormat format) {
    switch (format) {
    case TextureFormat::RGBA8_UNorm: return {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4};
    case TextureFormat::RGBA8_SRGB: return {GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE, 4};
    case TextureFormat::RGBA32_Float: return {GL_RGBA32F, GL_RGBA, GL_FLOAT, 16};
    case TextureFormat::D24_UNorm: return {GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, 4};
    case TextureFormat::D24_UNorm_S8_UInt: return {GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, 4};
    }
    return {};
}

GLint minFilter(const SamplerInfo& sampler) {
    const bool linear = sampler.minFilter == TexelFilter::Linear;
    switch (sampler.mipmapMode) {
    case MipmapMode::None: return linear ? GL_LINEAR : GL_NEAREST;
    case MipmapMode::Nearest: return linear ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST;
    case MipmapMode::Linear: return linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR;
    }
    return GL_NEAREST;
}

GLint addressMode(SamplerAddressMode mode) {
    switch (mode) {
    case SamplerAddressMode::Repeat: return GL_REPEAT;
    case SamplerAddressMode::MirroredRepeat: return GL_MIRRORED_REPEAT;
    case SamplerAddressMode::ClampToEdge: return GL_CLAMP_TO_EDGE;
    case SamplerAddressMode::ClampToBorder: return GL_CLAMP_TO_BORDER;
    }
    return GL_REPEAT;
}

// Uploads use client memory even when the host has configured a pixel-unpack buffer.
class TextureUploadState {
public:
    TextureUploadState() {
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture_);
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpackBuffer_);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        for (auto& setting : settings_) {
            glGetIntegerv(setting.key, &setting.previous);
            glPixelStorei(setting.key, setting.value);
        }
    }

    ~TextureUploadState() {
        for (const auto& setting : settings_) glPixelStorei(setting.key, setting.previous);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, unpackBuffer_);
        glBindTexture(GL_TEXTURE_2D, texture_);
    }

private:
    struct PixelStoreSetting { GLenum key; GLint value; GLint previous; };
    PixelStoreSetting settings_[5]{
        {GL_UNPACK_ALIGNMENT, 1, 0},
        {GL_UNPACK_ROW_LENGTH, 0, 0},
        {GL_UNPACK_SKIP_PIXELS, 0, 0},
        {GL_UNPACK_SKIP_ROWS, 0, 0},
        {GL_UNPACK_SWAP_BYTES, GL_FALSE, 0}
    };
    GLint texture_ = 0;
    GLint unpackBuffer_ = 0;
};
}

OpenGLRenderContext::Texture::Texture(const OpenGLRenderContext& owner, const TextureDesc& desc)
    : Texture2D(desc), owner_(owner) {}

OpenGLRenderContext::Texture::~Texture() {
    if (name_) glDeleteTextures(1, &name_);
}

bool OpenGLRenderContext::Texture::initialize(const TextureUpload2D* upload) {
    const auto& desc = desc_;
    const auto fail = [&](const std::string& reason) {
        Logger::Error("OpenGL texture storage failed. texture=" + desc.debugName +
            ", size=" + std::to_string(desc.width) + "x" + std::to_string(desc.height) + ", reason=" + reason);
        return false;
    };

    GLint maxSize = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxSize);
    if (!desc.width || !desc.height || maxSize <= 0 ||
        desc.width > static_cast<std::uint32_t>(maxSize) || desc.height > static_cast<std::uint32_t>(maxSize)) {
        return fail("invalid dimensions or exceeds GL_MAX_TEXTURE_SIZE");
    }

    const FormatInfo format = formatInfo(desc.format);
    const bool depthFormat = desc.format == TextureFormat::D24_UNorm || desc.format == TextureFormat::D24_UNorm_S8_UInt;
    const bool colorAttachment = hasUsage(desc.usage, TextureUsage::ColorAttachment);
    const bool depthAttachment = hasUsage(desc.usage, TextureUsage::DepthStencilAttachment);
    if (!format.storage || (depthFormat && colorAttachment) || (!depthFormat && depthAttachment)) {
        return fail("format does not support the requested attachment usage");
    }
    if ((colorAttachment || depthAttachment) && desc.sampler.mipmapMode != MipmapMode::None) {
        return fail("2D attachments currently require a single mip level");
    }

    const void* pixels = nullptr;
    std::vector<unsigned char> packed;
    if (upload) {
        constexpr auto maxBytes = (std::numeric_limits<std::size_t>::max)();
        if (desc.width > maxBytes / format.bytesPerPixel) return fail("row size overflow");
        const std::size_t rowBytes = desc.width * format.bytesPerPixel;
        const std::size_t pitch = upload->rowPitchBytes ? upload->rowPitchBytes : rowBytes;
        if (!upload->pixels || pitch < rowBytes || upload->sizeBytes < rowBytes ||
            desc.height - 1 > (upload->sizeBytes - rowBytes) / pitch) {
            return fail("upload span or row pitch does not cover the texture");
        }
        pixels = upload->pixels;
        if (pitch != rowBytes) {
            // The contract permits byte strides that GL_UNPACK_ROW_LENGTH cannot express.
            packed.resize(rowBytes * desc.height);
            const auto* src = static_cast<const unsigned char*>(pixels);
            for (std::size_t row = 0; row < desc.height; ++row) {
                std::memcpy(packed.data() + row * rowBytes, src + row * pitch, rowBytes);
            }
            pixels = packed.data();
        }
    }

    const auto operation = "texture storage for " + desc.debugName;
    reportPendingOpenGLErrors(operation);
    {
        TextureUploadState savedState;
        if (!name_) glGenTextures(1, &name_);
        if (!name_) {
            checkOpenGLErrors(operation);
            return fail("glGenTextures returned zero");
        }
        glBindTexture(GL_TEXTURE_2D, name_);
        glTexImage2D(GL_TEXTURE_2D, 0, format.storage, desc.width, desc.height, 0, format.components, format.type, pixels);

        const auto& sampler = desc.sampler;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minFilter(sampler));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, sampler.magFilter == TexelFilter::Linear ? GL_LINEAR : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, addressMode(sampler.addressMode));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, addressMode(sampler.addressMode));
        if (sampler.addressMode == SamplerAddressMode::ClampToBorder) {
            glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, &sampler.borderColor.x);
        }
        if (sampler.mipmapMode != MipmapMode::None) glGenerateMipmap(GL_TEXTURE_2D);
    }
    return checkOpenGLErrors(operation);
}

std::unique_ptr<Texture2D> OpenGLRenderContext::createTexture2D(const TextureDesc& desc, const TextureUpload2D* initialData) {
    std::unique_ptr<Texture> texture(new Texture(*this, desc));
    if (!texture->initialize(initialData)) return nullptr;
    return texture;
}

unsigned int OpenGLRenderContext::textureName(const Texture2D* texture, TextureUsage requiredUsage) const {
    if (!texture) return 0;
    const auto* glTexture = dynamic_cast<const Texture*>(texture);
    if (!glTexture || &glTexture->owner_ != this || !hasUsage(texture->desc().usage, requiredUsage)) {
        Logger::Error("OpenGL texture has the wrong usage or owner. texture=" + texture->desc().debugName);
        return 0;
    }
    return glTexture->name_;
}

void OpenGLRenderContext::bindTexture2D(std::uint32_t slot, const Texture2D* texture) {
    glActiveTexture(GL_TEXTURE0 + slot);
    glBindTexture(GL_TEXTURE_2D, textureName(texture, TextureUsage::Sampled));
}

NAMESPACE_END
