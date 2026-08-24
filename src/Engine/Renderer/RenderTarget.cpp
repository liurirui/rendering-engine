#include "RenderTarget.h"

#include <Base/Logger.h>
#include <algorithm>

NAMESPACE_START

namespace {
size_t bytesPerPixel(TextureFormat format) {
    switch (format) {
    case TextureFormat::RGBA32F: return 16;
    case TextureFormat::RGBA: return 4;
    case TextureFormat::RGB: return 3;
    case TextureFormat::RG: return 2;
    case TextureFormat::R:
    case TextureFormat::GRAY: return 1;
    case TextureFormat::Depth:
    case TextureFormat::Depth24_Stencil8: return 4;
    default: return 0;
    }
}
}

bool IsRenderTargetAllocationCompatible(const RenderTargetDesc& lhs, const RenderTargetDesc& rhs) {
    if (lhs.width != rhs.width || lhs.height != rhs.height || lhs.colors.size() != rhs.colors.size() ||
        lhs.depth.enabled != rhs.depth.enabled) {
        return false;
    }
    for (size_t index = 0; index < lhs.colors.size(); ++index) {
        if (lhs.colors[index].format != rhs.colors[index].format || lhs.colors[index].sampler != rhs.colors[index].sampler) {
            return false;
        }
    }
    return !lhs.depth.enabled || (lhs.depth.format == rhs.depth.format && lhs.depth.sampler == rhs.depth.sampler);
}

size_t EstimateRenderTargetBytes(const RenderTargetDesc& desc) {
    const size_t pixelCount = static_cast<size_t>((std::max)(1, desc.width)) * static_cast<size_t>((std::max)(1, desc.height));
    size_t bytes = 0;
    for (const RenderTargetColorDesc& color : desc.colors) bytes += pixelCount * bytesPerPixel(color.format);
    if (desc.depth.enabled) bytes += pixelCount * bytesPerPixel(desc.depth.format);
    return bytes;
}

RenderTarget::RenderTarget(RenderContext& renderContext, const RenderTargetDesc& desc)
    : renderContext_(renderContext), desc_(desc) {
    desc_.width = (std::max)(1, desc_.width);
    desc_.height = (std::max)(1, desc_.height);
    createAttachments();
}

void RenderTarget::createAttachments() {
    // FrameBufferInfo 中的 texture 指针只是非拥有视图，真正所有权在下面的 unique_ptr 中。
    framebuffer_.colorAttachments.clear();
    colorTextures_.clear();
    colorTextures_.reserve(desc_.colors.size());

    for (size_t i = 0; i < desc_.colors.size(); ++i) {
        const RenderTargetColorDesc& colorDesc = desc_.colors[i];
        std::unique_ptr<Texture2D> texture(renderContext_.createTexture2D(
            TextureUsage::RenderTarget, colorDesc.format, desc_.width, desc_.height, colorDesc.sampler));
        if (!texture) {
            Logger::Error("RenderTarget color attachment creation failed. target=" + desc_.debugName +
                ", attachment=" + std::to_string(i));
            continue;
        }

        ColorAttachment attachment;
        attachment.attachment = static_cast<unsigned int>(i);
        attachment.texture = texture.get();
        attachment.action = colorDesc.loadAction;
        attachment.clearColor = colorDesc.clearColor;
        framebuffer_.colorAttachments.emplace_back(attachment);
        colorTextures_.emplace_back(std::move(texture));
    }

    framebuffer_.depthStencilAttachment = DepthStencilAttachment();
    if (desc_.depth.enabled) {
        depthTexture_.reset(renderContext_.createTexture2D(
            TextureUsage::DepthStencil, desc_.depth.format, desc_.width, desc_.height, desc_.depth.sampler));
        if (!depthTexture_) {
            Logger::Error("RenderTarget depth attachment creation failed. target=" + desc_.debugName);
        }
        else {
            framebuffer_.depthStencilAttachment.texture = depthTexture_.get();
            framebuffer_.depthStencilAttachment.action = desc_.depth.loadAction;
            framebuffer_.depthStencilAttachment.depthClearValue = desc_.depth.clearDepth;
            framebuffer_.depthStencilAttachment.stencilClearValue = desc_.depth.clearStencil;
            framebuffer_.depthStencilAttachment.useStencil = desc_.depth.useStencil;
        }
    }

    if (framebuffer_.colorAttachments.empty() && !framebuffer_.depthStencilAttachment.texture) {
        Logger::Error("RenderTarget has no valid attachments. target=" + desc_.debugName);
    }
}

void RenderTarget::resize(int width, int height) {
    // 保留 texture ID，只重新分配 storage；这样引用该 attachment 的 FBO 无需重建。
    width = (std::max)(1, width);
    height = (std::max)(1, height);
    if (desc_.width == width && desc_.height == height) {
        return;
    }

    desc_.width = width;
    desc_.height = height;
    for (const std::unique_ptr<Texture2D>& texture : colorTextures_) {
        texture->resize(width, height);
    }
    if (depthTexture_) {
        depthTexture_->resize(width, height);
    }
}

void RenderTarget::updatePassDesc(const RenderTargetDesc& desc) {
    if (!IsRenderTargetAllocationCompatible(desc_, desc)) {
        Logger::Error("RenderTarget pass description is incompatible with existing allocation. target=" + desc_.debugName);
        return;
    }
    desc_.debugName = desc.debugName;
    for (size_t index = 0; index < desc_.colors.size(); ++index) {
        desc_.colors[index].loadAction = desc.colors[index].loadAction;
        desc_.colors[index].clearColor = desc.colors[index].clearColor;
        framebuffer_.colorAttachments[index].action = desc.colors[index].loadAction;
        framebuffer_.colorAttachments[index].clearColor = desc.colors[index].clearColor;
    }
    if (desc_.depth.enabled) {
        desc_.depth.loadAction = desc.depth.loadAction;
        desc_.depth.clearDepth = desc.depth.clearDepth;
        desc_.depth.clearStencil = desc.depth.clearStencil;
        desc_.depth.useStencil = desc.depth.useStencil;
        framebuffer_.depthStencilAttachment.action = desc.depth.loadAction;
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
