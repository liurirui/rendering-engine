#include "OpenGLRenderContext.h"
#include "OpenGLErrors.h"

#include <Base/Logger.h>
#include <glad.h>
#include <algorithm>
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
    StorageCharge storage_;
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
    case TextureFormat::R8_UNorm: return {GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1};
    case TextureFormat::RGBA8_UNorm: return {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4};
    case TextureFormat::RGBA8_SRGB: return {GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE, 4};
    case TextureFormat::BGRA8_UNorm: return {GL_RGBA8, GL_BGRA, GL_UNSIGNED_BYTE, 4};
    case TextureFormat::BGRA8_SRGB: return {GL_SRGB8_ALPHA8, GL_BGRA, GL_UNSIGNED_BYTE, 4};
    case TextureFormat::RG16_Float: return {GL_RG16F, GL_RG, GL_HALF_FLOAT, 4};
    case TextureFormat::RGBA16_Float: return {GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, 8};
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

GLenum textureTarget(TextureKind kind) {
    switch (kind) {
    case TextureKind::Cube: return GL_TEXTURE_CUBE_MAP;
    case TextureKind::ThreeD: return GL_TEXTURE_3D;
    default: return GL_TEXTURE_2D;
    }
}

GLenum textureBinding(GLenum target) {
    switch (target) {
    case GL_TEXTURE_CUBE_MAP: return GL_TEXTURE_BINDING_CUBE_MAP;
    case GL_TEXTURE_3D: return GL_TEXTURE_BINDING_3D;
    default: return GL_TEXTURE_BINDING_2D;
    }
}

// 即使宿主已绑定像素解包缓冲区，上传仍从客户端内存读取。
class TextureUploadState {
public:
    explicit TextureUploadState(GLenum target) : target_(target) {
        glGetIntegerv(textureBinding(target_), &texture_);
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
        glBindTexture(target_, texture_);
    }

private:
    GLenum target_;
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
    if (!name_) return;
    if (desc_.samples > 1) glDeleteRenderbuffers(1, &name_);
    else glDeleteTextures(1, &name_);
}

bool OpenGLRenderContext::supportsAttachmentSamples(TextureFormat format, TextureUsage usage, std::uint32_t samples) const {
    TextureDesc desc;
    desc.format = format;
    desc.usage = usage;
    desc.samples = samples;
    const bool depth = format == TextureFormat::D24_UNorm || format == TextureFormat::D24_UNorm_S8_UInt;
    const auto storage = formatInfo(format).storage;
    if (!storage || !validTextureSamples(desc, false) ||
        hasUsage(usage, TextureUsage::ColorAttachment) == depth ||
        hasUsage(usage, TextureUsage::DepthStencilAttachment) != depth) return false;
    if (samples == 1) return true;
    if (!glGetInternalformativ) return false;
    const std::string operation = "multisample format query";
    reportPendingOpenGLErrors(operation);
    GLint count = 0;
    glGetInternalformativ(GL_RENDERBUFFER, storage, GL_NUM_SAMPLE_COUNTS, 1, &count);
    std::vector<GLint> counts(count > 0 ? count : 0);
    if (count > 0) glGetInternalformativ(GL_RENDERBUFFER, storage, GL_SAMPLES, count, counts.data());
    return checkOpenGLErrors(operation) &&
        std::find(counts.begin(), counts.end(), static_cast<GLint>(samples)) != counts.end();
}

bool OpenGLRenderContext::supportsColorAttachmentBlend(TextureFormat format) const {
    if (!supportsAttachmentSamples(format, TextureUsage::ColorAttachment, 1)) return false;
    // OpenGL 4.2 核心路径支持浮点颜色混合，4.3 起可查询各颜色格式。
    if (!GLAD_GL_VERSION_4_3) return true;
    if (!glGetInternalformativ) return false;
    const auto operation = "color attachment blend format query";
    reportPendingOpenGLErrors(operation);
    GLint support = GL_NONE;
    glGetInternalformativ(GL_TEXTURE_2D, formatInfo(format).storage, GL_FRAMEBUFFER_BLEND, 1, &support);
    return checkOpenGLErrors(operation) && (support == GL_FULL_SUPPORT || support == GL_CAVEAT_SUPPORT || support == GL_TRUE);
}

bool OpenGLRenderContext::Texture::initialize(const TextureUpload2D* upload) {
    const auto& desc = desc_;
    const auto fail = [&](const std::string& reason) {
        Logger::Error("OpenGL texture storage failed. texture=" + desc.debugName +
            ", size=" + std::to_string(desc.width) + "x" + std::to_string(desc.height) + "x" + std::to_string(desc.depth) + ", reason=" + reason);
        return false;
    };

    if (!validTextureSamples(desc, upload != nullptr)) return fail("invalid texture usage, upload or sample count");
    GLint maxSize = 0;
    const bool cube = desc.kind == TextureKind::Cube;
    const bool volume = desc.kind == TextureKind::ThreeD;
    if (volume && !glTexImage3D) return fail("missing 3D texture allocation entry point");
    glGetIntegerv(desc.samples > 1 ? GL_MAX_RENDERBUFFER_SIZE :
        (cube ? GL_MAX_CUBE_MAP_TEXTURE_SIZE : volume ? GL_MAX_3D_TEXTURE_SIZE : GL_MAX_TEXTURE_SIZE), &maxSize);
    if (!desc.width || !desc.height || maxSize <= 0 || largestTextureExtent(desc) > static_cast<std::uint32_t>(maxSize)) {
        return fail("invalid dimensions or exceeds the storage limit");
    }

    const FormatInfo format = formatInfo(desc.format);
    const bool depthFormat = desc.format == TextureFormat::D24_UNorm || desc.format == TextureFormat::D24_UNorm_S8_UInt;
    const bool colorAttachment = hasUsage(desc.usage, TextureUsage::ColorAttachment);
    const bool depthAttachment = hasUsage(desc.usage, TextureUsage::DepthStencilAttachment);
    if (!format.storage || (depthFormat && colorAttachment) || (!depthFormat && depthAttachment)) {
        return fail("format does not support the requested attachment usage");
    }
    if (desc.samples > 1) {
        if (!owner_.supportsAttachmentSamples(desc.format, desc.usage, desc.samples)) {
            return fail("unsupported sample count");
        }
        const auto operation = "multisample storage for " + desc.debugName;
        reportPendingOpenGLErrors(operation);
        GLint previous = 0;
        GLint samples = 0;
        glGetIntegerv(GL_RENDERBUFFER_BINDING, &previous);
        glGenRenderbuffers(1, &name_);
        if (name_) {
            glBindRenderbuffer(GL_RENDERBUFFER, name_);
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, desc.samples, format.storage, desc.width, desc.height);
            glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &samples);
            glBindRenderbuffer(GL_RENDERBUFFER, previous);
        }
        return checkOpenGLErrors(operation) && (samples == static_cast<GLint>(desc.samples) ||
            fail("renderbuffer storage did not provide the requested sample count"));
    }
    const auto levelCount = textureMipCount(desc);
    if (levelCount > 32 || (largestTextureExtent(desc) >> (levelCount - 1)) == 0) {
        return fail("invalid mip level count");
    }
    if (cube && (desc.width != desc.height || upload)) {
        return fail("cube storage requires square faces and uploading through its attachment views");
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
            // 接口允许按字节指定行跨度，某些跨度无法用 GL_UNPACK_ROW_LENGTH 表示。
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
        const auto target = textureTarget(desc.kind);
        TextureUploadState savedState(target);
        if (!name_) glGenTextures(1, &name_);
        if (!name_) {
            checkOpenGLErrors(operation);
            return fail("glGenTextures returned zero");
        }
        glBindTexture(target, name_);
        for (std::uint32_t mip = 0; mip < levelCount; ++mip) {
            const auto width = mipExtent(desc.width, mip);
            const auto height = mipExtent(desc.height, mip);
            if (volume) {
                glTexImage3D(target, mip, format.storage, width, height, mipExtent(desc.depth, mip), 0,
                    format.components, format.type, nullptr);
                continue;
            }
            for (std::uint32_t layer = 0; layer < (cube ? 6u : 1u); ++layer) {
                const auto imageTarget = cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer : GL_TEXTURE_2D;
                glTexImage2D(imageTarget, mip, format.storage, width, height, 0, format.components,
                    format.type, mip == 0 ? pixels : nullptr);
            }
        }

        const auto& sampler = desc.sampler;
        glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, levelCount - 1);
        glTexParameteri(target, GL_TEXTURE_MIN_FILTER, minFilter(sampler));
        glTexParameteri(target, GL_TEXTURE_MAG_FILTER, sampler.magFilter == TexelFilter::Linear ? GL_LINEAR : GL_NEAREST);
        glTexParameteri(target, GL_TEXTURE_WRAP_S, addressMode(sampler.addressMode));
        glTexParameteri(target, GL_TEXTURE_WRAP_T, addressMode(sampler.wrapV()));
        if (cube || volume) glTexParameteri(target, GL_TEXTURE_WRAP_R, addressMode(sampler.addressMode));
        if (sampler.addressMode == SamplerAddressMode::ClampToBorder ||
            sampler.wrapV() == SamplerAddressMode::ClampToBorder) {
            glTexParameterfv(target, GL_TEXTURE_BORDER_COLOR, &sampler.borderColor.x);
        }
        if (upload && levelCount > 1) glGenerateMipmap(target);
    }
    return checkOpenGLErrors(operation);
}

std::unique_ptr<Texture2D> OpenGLRenderContext::createTexture(const TextureDesc& desc, const TextureUpload2D* initialData) {
    if (hasUsage(desc.usage, TextureUsage::Storage) &&
        (!validStorageImageDesc(desc) || !supportsStorageImageFormat(desc.format, desc.kind))) return {};
    std::unique_ptr<Texture> texture(new Texture(*this, desc));
    if (!texture->initialize(initialData)) return nullptr;
    const auto kind = desc.samples > 1 ? StorageClass::Multisample :
        desc.kind == TextureKind::Cube ? StorageClass::Cube :
        desc.kind == TextureKind::ThreeD ? StorageClass::Volume : StorageClass::Texture2D;
    texture->storage_.assign(memory_, kind, textureStorageBytes(desc));
    return texture;
}

unsigned int OpenGLRenderContext::imageNativeFormat(TextureFormat format) {
    return storageImageFormat(format) ? static_cast<unsigned int>(formatInfo(format).storage) : 0;
}

static bool supportsStorageImageTarget(GLenum target, GLenum native, const std::optional<ComputeCapabilities>& capabilities) {
    if (!native) return false;
    if (!capabilities || !capabilities->maxStorageImagesPerStage) return false;
    GLint load = GL_NONE, store = GL_NONE;
    glGetInternalformativ(target, native, GL_SHADER_IMAGE_LOAD, 1, &load);
    glGetInternalformativ(target, native, GL_SHADER_IMAGE_STORE, 1, &store);
    const auto supported = [](GLint value) { return value == GL_FULL_SUPPORT || value == GL_CAVEAT_SUPPORT; };
    return supported(load) && supported(store);
}

bool OpenGLRenderContext::supportsStorageImageFormat(TextureFormat format) const {
    return supportsStorageImageTarget(GL_TEXTURE_2D, imageNativeFormat(format), computeCapabilities());
}

bool OpenGLRenderContext::supportsStorageImageFormat(TextureFormat format, TextureKind kind) const {
    if (kind == TextureKind::TwoD) return supportsStorageImageFormat(format);
    return kind == TextureKind::ThreeD && glTexImage3D &&
        supportsStorageImageTarget(GL_TEXTURE_3D, imageNativeFormat(format), computeCapabilities());
}

bool OpenGLRenderContext::transitionTexture(const Texture2D& texture, TextureAccess access, const TextureSubresourceRange& range) {
    if (!textureSupportsAccess(texture.desc(), access)) return false;
    if (!hasUsage(texture.desc().usage, TextureUsage::Storage)) return true;
    const auto mips = textureMipCount(texture.desc());
    if (!passStates_.empty() || !glMemoryBarrier || !textureName(&texture, TextureUsage::Storage) ||
        range.firstMip >= mips || range.mipCount > mips - range.firstMip || range.firstLayer != 0 || range.layerCount > 1) {
        return false;
    }
    // GL 按消费者的访问类别同步，可写视图的范围由图像绑定选择。
    GLbitfield bits = 0;
    if (isStorageAccess(access)) bits = GL_SHADER_IMAGE_ACCESS_BARRIER_BIT;
    else if (access == TextureAccess::ShaderSample) bits = GL_TEXTURE_FETCH_BARRIER_BIT;
    else if (access == TextureAccess::ColorAttachment || access == TextureAccess::ResolveDestination) bits = GL_FRAMEBUFFER_BARRIER_BIT;
    if (access == TextureAccess::StorageOverwriteWithClear) bits |= GL_TEXTURE_UPDATE_BARRIER_BIT;
    if (!bits) return false;
    glMemoryBarrier(bits);
    return checkErrors("OpenGL storage image barrier");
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

std::unique_ptr<Texture2D> OpenGLRenderContext::copyPreview(const Texture2D& source) {
    auto desc = source.desc();
    if (!passStates_.empty() || desc.kind != TextureKind::TwoD || desc.samples != 1) return {};
    const bool depth = hasUsage(desc.usage, TextureUsage::DepthStencilAttachment);
    const auto usage = depth ? TextureUsage::DepthStencilAttachment : TextureUsage::ColorAttachment;
    const auto from = textureName(&source, usage);
    if (!from) return {};
    desc.debugName = "graph/preview";
    desc.usage = usage | TextureUsage::Sampled;
    desc.mipLevels = 1;
    desc.sampler = {};
    desc.sampler.minFilter = desc.sampler.magFilter = TexelFilter::Nearest;
    desc.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    auto image = createTexture(desc);
    if (!image) return {};
    const auto to = textureName(image.get(), usage);
    if (!to) return {};

    // 4.2 也支持同格式帧缓冲复制。两个临时帧缓冲隔离读写选择，不改变宿主附件状态。
    GLint read = 0, draw = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    const bool scissor = glIsEnabled(GL_SCISSOR_TEST), srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
    GLuint fbo[2]{};
    glGenFramebuffers(2, fbo);
    const auto attach = [&](GLuint name, GLuint texture) {
        if (!name) return false;
        glBindFramebuffer(GL_FRAMEBUFFER, name);
        glFramebufferTexture2D(GL_FRAMEBUFFER, depth ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0,
            GL_TEXTURE_2D, texture, 0);
        glReadBuffer(depth ? GL_NONE : GL_COLOR_ATTACHMENT0);
        glDrawBuffer(depth ? GL_NONE : GL_COLOR_ATTACHMENT0);
        return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    };
    const bool ready = attach(fbo[0], from) && attach(fbo[1], to);
    if (ready) {
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_FRAMEBUFFER_SRGB);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo[0]);
        glBlitFramebuffer(0, 0, desc.width, desc.height, 0, 0, desc.width, desc.height,
            depth ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT, GL_NEAREST);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        if (srgb) glEnable(GL_FRAMEBUFFER_SRGB);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
    glDeleteFramebuffers(2, fbo);
    if (!checkErrors("graph preview copy") || !ready) return {};
    return image;
}

void OpenGLRenderContext::bindTexture(std::uint32_t slot, const Texture2D* texture, TextureKind kind) {
    glActiveTexture(GL_TEXTURE0 + slot);
    const auto target = textureTarget(kind);
    if (texture && texture->desc().kind != kind) {
        Logger::Error("Texture dimension does not match the shader sampler. texture=" + texture->desc().debugName);
        glBindTexture(target, 0);
        return;
    }
    glBindTexture(target, textureName(texture, TextureUsage::Sampled));
}

bool OpenGLRenderContext::bindPassTexture2D(std::uint32_t slot, const Texture2D& texture) {
    return bindPassTexture(slot, texture, TextureKind::TwoD);
}

bool OpenGLRenderContext::bindPassTexture3D(std::uint32_t slot, const Texture2D& texture) {
    return bindPassTexture(slot, texture, TextureKind::ThreeD);
}

bool OpenGLRenderContext::bindPassTexture(std::uint32_t slot, const Texture2D& texture, TextureKind kind) {
    if (passStates_.empty() || texture.desc().kind != kind) return false;
    const auto name = textureName(&texture, TextureUsage::Sampled);
    GLint unitCount = 0;
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &unitCount);
    if (!name || unitCount <= 0 || slot >= static_cast<std::uint32_t>(unitCount)) return false;

    GLint activeUnit = GL_TEXTURE0;
    GLint previousName = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &activeUnit);
    const auto unit = GL_TEXTURE0 + slot;
    const auto target = textureTarget(kind);
    auto& bindings = passStates_.back().textures;
    // OpenGL 的同一采样槽按纹理目标分别保存绑定。
    const auto matches = [slot, target](const auto& binding) { return binding.slot == slot && binding.target == target; };
    if (std::none_of(bindings.begin(), bindings.end(), matches)) {
        glActiveTexture(unit);
        glGetIntegerv(textureBinding(target), &previousName);
        glActiveTexture(activeUnit);
        bindings.push_back({slot, target, static_cast<unsigned int>(previousName)});
    }
    glActiveTexture(unit);
    glBindTexture(target, name);
    glActiveTexture(activeUnit);
    return true;
}

void OpenGLRenderContext::restorePassTexture2D(std::uint32_t slot) noexcept {
    restorePassTexture(slot, TextureKind::TwoD);
}

void OpenGLRenderContext::restorePassTexture3D(std::uint32_t slot) noexcept {
    restorePassTexture(slot, TextureKind::ThreeD);
}

void OpenGLRenderContext::restorePassTexture(std::uint32_t slot, TextureKind kind) noexcept {
    if (passStates_.empty()) return;
    const auto target = textureTarget(kind);
    auto& bindings = passStates_.back().textures;
    const auto found = std::find_if(bindings.begin(), bindings.end(), [slot, target](const auto& binding) {
        return binding.slot == slot && binding.target == target;
    });
    if (found == bindings.end()) return;
    GLint activeUnit = GL_TEXTURE0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &activeUnit);
    glActiveTexture(GL_TEXTURE0 + slot);
    glBindTexture(target, found->previousName);
    glActiveTexture(activeUnit);
    bindings.erase(found);
}

bool OpenGLRenderContext::generateMipmaps(const Texture2D& texture) {
    const auto name = textureName(&texture, TextureUsage::Sampled);
    if (!name || texture.desc().kind == TextureKind::ThreeD || textureMipCount(texture.desc()) <= 1) return false;
    const bool cube = texture.desc().kind == TextureKind::Cube;
    const GLenum target = cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;
    GLint previous = 0;
    glGetIntegerv(cube ? GL_TEXTURE_BINDING_CUBE_MAP : GL_TEXTURE_BINDING_2D, &previous);
    const auto operation = "mipmap generation for " + texture.desc().debugName;
    reportPendingOpenGLErrors(operation);
    glBindTexture(target, name);
    glGenerateMipmap(target);
    glBindTexture(target, previous);
    return checkOpenGLErrors(operation);
}

NAMESPACE_END
