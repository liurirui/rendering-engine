#include "RenderTarget.h"

#include <Base/Logger.h>
#include <algorithm>

NAMESPACE_START

namespace {
size_t bytesPerPixel(TextureFormat format) {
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

TextureUsage colorUsage(const RenderTargetColorDesc& color, std::uint32_t samples) {
    if (samples > 1) return TextureUsage::ColorAttachment | TextureUsage::ResolveSource;
    const auto usage = TextureUsage::ColorAttachment | TextureUsage::Sampled;
    return color.resolveDestination ? usage | TextureUsage::ResolveDestination : usage;
}

TextureUsage depthUsage(std::uint32_t samples) {
    return samples > 1 ? TextureUsage::DepthStencilAttachment :
        TextureUsage::DepthStencilAttachment | TextureUsage::Sampled;
}
}

bool IsRenderTargetAllocationCompatible(const RenderTargetDesc& lhs, const RenderTargetDesc& rhs) {
    if (lhs.width != rhs.width || lhs.height != rhs.height || lhs.colors.size() != rhs.colors.size() ||
        lhs.depth.enabled != rhs.depth.enabled || lhs.samples != rhs.samples) {
        return false;
    }
    for (size_t index = 0; index < lhs.colors.size(); ++index) {
        if (lhs.colors[index].format != rhs.colors[index].format || lhs.colors[index].sampler != rhs.colors[index].sampler ||
            colorUsage(lhs.colors[index], lhs.samples) != colorUsage(rhs.colors[index], rhs.samples)) {
            return false;
        }
    }
    return !lhs.depth.enabled || (lhs.depth.format == rhs.depth.format &&
        lhs.depth.sampler == rhs.depth.sampler && lhs.depth.useStencil == rhs.depth.useStencil);
}

size_t EstimateRenderTargetBytes(const RenderTargetDesc& desc) {
    const size_t pixelCount = static_cast<size_t>((std::max)(1, desc.width)) * static_cast<size_t>((std::max)(1, desc.height));
    size_t bytes = 0;
    for (const RenderTargetColorDesc& color : desc.colors) bytes += pixelCount * bytesPerPixel(color.format);
    if (desc.depth.enabled) bytes += pixelCount * bytesPerPixel(desc.depth.format);
    return bytes * desc.samples;
}

bool SupportsRenderTargetSamples(const RenderContext& context, const RenderTargetDesc& desc) {
    for (const auto& color : desc.colors) {
        if (!context.supportsAttachmentSamples(color.format, colorUsage(color, desc.samples), desc.samples)) return false;
    }
    return !desc.depth.enabled || context.supportsAttachmentSamples(desc.depth.format, depthUsage(desc.samples), desc.samples);
}

TextureDesc describeRenderTargetColor(const RenderTargetColorDesc& color, int width, int height,
    std::uint32_t samples) {
    TextureDesc desc;
    desc.width = (std::max)(1, width);
    desc.height = (std::max)(1, height);
    desc.samples = samples;
    desc.format = color.format;
    desc.usage = colorUsage(color, samples);
    desc.sampler = color.sampler;
    return desc;
}

TextureDesc describeRenderTargetDepth(const RenderTargetDepthDesc& depth, int width, int height,
    std::uint32_t samples) {
    TextureDesc desc;
    desc.width = (std::max)(1, width);
    desc.height = (std::max)(1, height);
    desc.samples = samples;
    desc.format = depth.format;
    desc.usage = depthUsage(samples);
    desc.sampler = depth.sampler;
    return desc;
}

RenderTarget::RenderTarget(RenderContext& renderContext, const RenderTargetDesc& desc)
    : renderContext_(renderContext), desc_(desc) {
    desc_.width = (std::max)(1, desc_.width);
    desc_.height = (std::max)(1, desc_.height);
    createAttachments(desc_.width, desc_.height);
}

bool RenderTarget::createAttachments(int width, int height) {
    std::vector<std::unique_ptr<Texture2D>> colors;
    std::unique_ptr<Texture2D> depth;
    FrameBufferInfo candidate;
    const auto& debugName = desc_.debugName;
    for (size_t i = 0; i < desc_.colors.size(); ++i) {
        const auto& color = desc_.colors[i];
        auto colorDesc = describeRenderTargetColor(color, width, height, desc_.samples);
        colorDesc.debugName = debugName + ":color" + std::to_string(i);
        auto texture = renderContext_.createTexture2D(colorDesc);
        if (!texture) return false;

        ColorAttachment attachment;
        attachment.attachment = static_cast<unsigned int>(i);
        attachment.texture = texture.get();
        attachment.action = color.loadAction;
        attachment.storeAction = color.storeAction;
        attachment.clearColor = color.clearColor;
        candidate.colorAttachments.emplace_back(attachment);
        colors.emplace_back(std::move(texture));
    }

    auto& depthAttachment = candidate.depthStencilAttachment;
    if (desc_.depth.enabled) {
        auto desc = describeRenderTargetDepth(desc_.depth, width, height, desc_.samples);
        desc.debugName = debugName + ":depth";
        depth = renderContext_.createTexture2D(desc);
        if (!depth) return false;
        depthAttachment.texture = depth.get();
        depthAttachment.action = desc_.depth.loadAction;
        depthAttachment.storeAction = desc_.depth.storeAction;
        depthAttachment.depthClearValue = desc_.depth.clearDepth;
        depthAttachment.stencilClearValue = desc_.depth.clearStencil;
        depthAttachment.useStencil = desc_.depth.useStencil;
    }

    if (!renderContext_.prepareFramebuffer(candidate)) {
        Logger::Error("RenderTarget framebuffer unavailable. target=" + debugName);
        return false;
    }

    // 交换后由候选对象持有旧帧缓冲，先释放旧帧缓冲，再释放旧纹理。
    framebuffer_.swap(candidate);
    colorTextures_.swap(colors);
    depthTexture_.swap(depth);
    desc_.width = width;
    desc_.height = height;
    return true;
}

bool RenderTarget::isValid() const {
    return !colorTextures_.empty() || depthTexture_ != nullptr;
}

bool RenderTarget::resize(int width, int height) {
    if (width <= 0 || height <= 0) return false;
    if (width == desc_.width && height == desc_.height && isValid()) return true;
    return createAttachments(width, height);
}

void RenderTarget::updatePassDesc(const RenderTargetDesc& desc) {
    if (!IsRenderTargetAllocationCompatible(desc_, desc)) {
        Logger::Error("RenderTarget pass description is incompatible with existing allocation. target=" + desc_.debugName);
        return;
    }
    desc_.debugName = desc.debugName;
    for (size_t index = 0; index < desc_.colors.size(); ++index) {
        desc_.colors[index].loadAction = desc.colors[index].loadAction;
        desc_.colors[index].storeAction = desc.colors[index].storeAction;
        desc_.colors[index].clearColor = desc.colors[index].clearColor;
        framebuffer_.colorAttachments[index].action = desc.colors[index].loadAction;
        framebuffer_.colorAttachments[index].storeAction = desc.colors[index].storeAction;
        framebuffer_.colorAttachments[index].clearColor = desc.colors[index].clearColor;
    }
    if (desc_.depth.enabled) {
        desc_.depth.loadAction = desc.depth.loadAction;
        desc_.depth.storeAction = desc.depth.storeAction;
        desc_.depth.clearDepth = desc.depth.clearDepth;
        desc_.depth.clearStencil = desc.depth.clearStencil;
        desc_.depth.useStencil = desc.depth.useStencil;
        framebuffer_.depthStencilAttachment.action = desc.depth.loadAction;
        framebuffer_.depthStencilAttachment.storeAction = desc.depth.storeAction;
        framebuffer_.depthStencilAttachment.depthClearValue = desc.depth.clearDepth;
        framebuffer_.depthStencilAttachment.stencilClearValue = desc.depth.clearStencil;
        framebuffer_.depthStencilAttachment.useStencil = desc.depth.useStencil;
    }
}

Texture2D* RenderTarget::colorTexture(size_t index) {
    return index < colorTextures_.size() ? colorTextures_[index].get() : nullptr;
}

const Texture2D* RenderTarget::colorTexture(size_t index) const {
    return index < colorTextures_.size() ? colorTextures_[index].get() : nullptr;
}

NAMESPACE_END
