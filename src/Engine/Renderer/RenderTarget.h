#pragma once

#include <Base/Constants.h>
#include <RHI/Texture2D.h>
#include <RHI/RenderContext.h>
#include <glm/vec4.hpp>
#include <memory>
#include <string>
#include <vector>

NAMESPACE_START

struct RenderTargetColorDesc {
    TextureFormat format = TextureFormat::RGBA32_Float;
    SamplerInfo sampler;
    AttachmentAction loadAction = AttachmentAction::Clear;
    glm::vec4 clearColor = glm::vec4(0.0f);
    bool resolveDestination = false;
    AttachmentStoreAction storeAction = AttachmentStoreAction::Store;
};

struct RenderTargetDepthDesc {
    bool enabled = false;
    TextureFormat format = TextureFormat::D24_UNorm_S8_UInt;
    SamplerInfo sampler;
    AttachmentAction loadAction = AttachmentAction::Clear;
    double clearDepth = 1.0;
    uint32_t clearStencil = 0;
    bool useStencil = true;
    AttachmentStoreAction storeAction = AttachmentStoreAction::Store;
    bool resolve = false; // 多采样附件作为解析源，单采样附件作为解析目标。
};

struct RenderTargetDesc {
    std::string debugName;
    int width = 1;
    int height = 1;
    std::vector<RenderTargetColorDesc> colors;
    RenderTargetDepthDesc depth;
    std::uint32_t samples = 1;
};

// 用于资源池匹配的分配描述。debugName 与清屏值属于调试/Pass 行为，不能影响 GPU
// attachment 是否可复用；尺寸、格式、采样器和 depth 配置才决定分配兼容性。
bool IsRenderTargetAllocationCompatible(const RenderTargetDesc& lhs, const RenderTargetDesc& rhs);
size_t EstimateRenderTargetBytes(const RenderTargetDesc& desc);
bool SupportsRenderTargetSamples(const RenderContext& context, const RenderTargetDesc& desc);
TextureDesc describeRenderTargetColor(const RenderTargetColorDesc& color, int width, int height,
    std::uint32_t samples);
TextureDesc describeRenderTargetDepth(const RenderTargetDepthDesc& depth, int width, int height,
    std::uint32_t samples);

// RenderTarget 持有一个帧缓冲的附件纹理，统一管理尺寸和生命周期。
class RenderTarget final {
public:
    RenderTarget(RenderContext& renderContext, const RenderTargetDesc& desc);
    ~RenderTarget() = default;

    RenderTarget(const RenderTarget&) = delete;
    RenderTarget& operator=(const RenderTarget&) = delete;

    bool resize(int width, int height);
    bool isValid() const;
    // 池复用 attachment 后，Pass 级 load/clear/debug 描述仍必须刷新；这些字段不影响
    // 分配兼容性，却会直接影响 beginRendering 的清屏行为。
    void updatePassDesc(const RenderTargetDesc& desc);

    FrameBufferInfo& framebuffer() { return framebuffer_; }
    const FrameBufferInfo& framebuffer() const { return framebuffer_; }

    Texture2D* colorTexture(size_t index = 0);
    const Texture2D* colorTexture(size_t index = 0) const;
    Texture2D* depthTexture() { return depthTexture_.get(); }
    const Texture2D* depthTexture() const { return depthTexture_.get(); }

    int width() const { return desc_.width; }
    int height() const { return desc_.height; }
    const RenderTargetDesc& desc() const { return desc_; }
    const std::string& debugName() const { return desc_.debugName; }

private:
    bool createAttachments(int width, int height);

    RenderContext& renderContext_;
    RenderTargetDesc desc_;
    std::vector<std::unique_ptr<Texture2D>> colorTextures_;
    std::unique_ptr<Texture2D> depthTexture_;
    FrameBufferInfo framebuffer_;
};

NAMESPACE_END
