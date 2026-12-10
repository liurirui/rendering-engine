#pragma once

#include<Base/Constants.h>
#include <RHI/Geometry.h>
#include <RHI/Texture2D.h>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

NAMESPACE_START

class Shader;

struct DepthStencilState {
    bool depthTest = true;
    bool depthWrite = true;
};

enum class AttachmentAction {
    Load,
    None = Load, // Compatibility with the original spelling for preserving contents.
    Clear
};

struct ColorAttachment {
    unsigned int attachment = 0;
    Texture2D* texture = nullptr;
    TextureSubresource subresource;
    AttachmentAction action = AttachmentAction::Clear;
    glm::vec4 clearColor;
};

struct DepthStencilAttachment {
    unsigned int attachment = 0;
    Texture2D* texture = nullptr;
    TextureSubresource subresource;
    AttachmentAction action = AttachmentAction::Clear;
    double depthClearValue = 1.0;
    uint32_t stencilClearValue = 0;
    bool useStencil = true;

};

enum class CullMode : uint32_t {
    None,
    Back,
    Front
};

enum class FrontFaceDir : uint32_t {
    CW,
    CCW
};

enum class BlendFactor : uint32_t {
    Zero,
    One,
    SrcColor,
    OneMinusSrcColor,
    DstColor,
    OneMinusDstColor,
    SrcAlpha,
    OneMinusSrcAlpha,
    DstAlpha,
    OneMinusDstAlpha,
    ConstantColor,
    OneMinusConstantColor,
    ConstantAlpha,
    OneMinusConstantAlpha,
    SrcAlphaSaturate,
    Src1Color,
    OneMinusSrc1Color,
    Src1Alpha,
    OneMinusSrc1Alpha
};

enum class BlendOp : uint32_t {
    Add,
    Subtract,
    ReverseSubtract,
    Min,
    Max
};

struct BlendState {

    bool enabled = false;

    BlendFactor srcColor = BlendFactor::One;
    BlendFactor destColor = BlendFactor::OneMinusSrcAlpha;
    BlendOp colorOp = BlendOp::Add;

    BlendFactor srcAlpha = BlendFactor::One;
    BlendFactor destAlpha = BlendFactor::OneMinusSrcAlpha;
    BlendOp alphaOp = BlendOp::Add;

    BlendState() = default;
    BlendState(BlendFactor srcColor, BlendFactor destColor, BlendFactor srcAlpha, BlendFactor destAlpha, BlendOp colorOp = BlendOp::Add, BlendOp alphaOp = BlendOp::Add) : enabled(true), srcColor(srcColor), destColor(destColor), colorOp(colorOp), srcAlpha(srcAlpha), destAlpha(destAlpha), alphaOp(alphaOp) {}
};

struct PipelineColorBlendAttachment {
    uint32_t attachment = 0;
    BlendState blendState;
};

struct PipelineColorBlendState {
    std::vector<PipelineColorBlendAttachment> attachmentsBlendState;
};

struct PipelineRasterizationState {
    CullMode cullMode = CullMode::Back;
    FrontFaceDir frontFaceDir = FrontFaceDir::CCW;
    float depthBiasSlope = 0.0f;
    float depthBiasConstant = 0.0f;
    PipelineColorBlendState blendState;
};

struct GraphicsPipeline {
    Shader* shader = nullptr;
    PipelineRasterizationState rasterizationState;
};

struct FramebufferResource {
    virtual ~FramebufferResource() = default;
};

struct RenderArea {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

inline bool resolveRenderArea(const RenderArea& requested, int width, int height, RenderArea& area) {
    area = requested;
    if (area.x < 0 || area.y < 0 || area.x >= width || area.y >= height) return false;
    if (!area.width && !area.height) {
        area.width = width - area.x;
        area.height = height - area.y;
    }
    return area.width > 0 && area.height > 0 && area.width <= width - area.x && area.height <= height - area.y;
}

struct FrameBufferInfo {
    // Attachment identity is fixed once prepared. Replace the descriptor to change attachments.
    std::vector<ColorAttachment> colorAttachments;
    DepthStencilAttachment depthStencilAttachment;
    std::unique_ptr<FramebufferResource> resource;
    // Zero width and height use the remaining attachment extent from the offset.
    RenderArea area;

    void swap(FrameBufferInfo& other) noexcept {
        resource.swap(other.resource);
        colorAttachments.swap(other.colorAttachments);
        std::swap(depthStencilAttachment, other.depthStencilAttachment);
        std::swap(area, other.area);
    }

};

inline bool compatibleColorResolve(const FrameBufferInfo& source, const FrameBufferInfo& destination) {
    if (source.colorAttachments.empty() ||
        source.colorAttachments.size() != destination.colorAttachments.size()) return false;
    for (std::size_t index = 0; index < source.colorAttachments.size(); ++index) {
        const auto& src = source.colorAttachments[index];
        const auto& dst = destination.colorAttachments[index];
        if (!src.texture || !dst.texture || src.subresource.mipLevel || src.subresource.layer ||
            dst.subresource.mipLevel || dst.subresource.layer) return false;
        const auto& a = src.texture->desc();
        const auto& b = dst.texture->desc();
        if (!validTextureSamples(a, false) || !validTextureSamples(b, false) ||
            a.format != b.format || a.width != b.width || a.height != b.height ||
            !hasUsage(a.usage, TextureUsage::ResolveSource) ||
            !hasUsage(b.usage, TextureUsage::ResolveDestination)) return false;
        // This resolve only addresses mip zero, layer zero of each destination.
        for (std::size_t previous = 0; previous < index; ++previous) {
            if (destination.colorAttachments[previous].texture == dst.texture) return false;
        }
    }
    return true;
}

struct ComputeWorkGroupLimits {
    std::array<std::uint32_t, 3> maxGroupCount{}; // Groups per dispatch, by axis.
    std::array<std::uint32_t, 3> maxGroupSize{};  // Local invocations per group, by axis.
    std::uint32_t maxInvocationsPerGroup = 0;     // Limit on the product of the local dimensions.
};

struct RenderDeviceInfo {
    std::string deviceName;
    // Current OpenGL context version or the selected Vulkan physical device's advertised version.
    std::uint32_t apiMajor = 0;
    std::uint32_t apiMinor = 0;
    std::string driverDescription;
    // Device-wide upper bounds, before format, usage and implementation restrictions; zero means unreported.
    std::uint32_t maxTexture2DDimension = 0;
    std::uint32_t maxSimultaneousColorOutputs = 0;
    // Native device diagnostics. An absent value means the limits are unavailable.
    std::optional<ComputeWorkGroupLimits> computeWorkGroups;
};

class RenderContext
{

public:
    // Diagnostic snapshot. Backends without a ready device may return no information.
    virtual std::optional<RenderDeviceInfo> deviceInfo() const { return std::nullopt; }

    // Creates a backend program object before any source is compiled.
    virtual std::unique_ptr<Shader> createShader(const std::string& debugName) = 0;

    // Returns an owned resource on success. The caller may release initialData after this call.
    virtual std::unique_ptr<Texture2D> createTexture(const TextureDesc& desc,
        const TextureUpload2D* initialData = nullptr) = 0;
    std::unique_ptr<Texture2D> createTexture2D(const TextureDesc& desc, const TextureUpload2D* initialData = nullptr) {
        return createTexture(desc, initialData);
    }
    virtual void bindTexture(std::uint32_t slot, const Texture2D* texture, TextureKind kind) = 0;
    void bindTexture2D(std::uint32_t slot, const Texture2D* texture) { bindTexture(slot, texture, TextureKind::TwoD); }
    virtual bool generateMipmaps(const Texture2D& texture) = 0;
    virtual bool checkErrors(const char* operation) = 0;
    virtual bool transitionTexture(const Texture2D&, TextureAccess, const TextureSubresourceRange&) { return true; }
    virtual bool supportsAttachmentSamples(TextureFormat, TextureUsage, std::uint32_t samples) const {
        return samples == 1;
    }
    // Resolve matching full-size linear color attachments into distinct single-sample destinations.
    // Prepare both framebuffers first. After ending the source pass, transition each color attachment
    // to ResolveSource or ResolveDestination as appropriate. Call outside a render pass
    // and within an active frame on Vulkan.
    // The caller may publish the destinations only if recording succeeds for the entire set.
    virtual bool resolveColors(const FrameBufferInfo&, const FrameBufferInfo&) { return false; }

    // Prepare without clearing attachments or changing the caller's current framebuffer.
    virtual bool prepareFramebuffer(FrameBufferInfo& fbo) = 0;
    // On failure the previous framebuffer remains bound and no attachment is cleared.
    virtual bool beginRendering(FrameBufferInfo& fbo) = 0;

    virtual void endRendering() = 0;

    virtual void setDepthStencilState(const DepthStencilState& depthStencilState) = 0;

    virtual void bindPipeline(GraphicsPipeline & pipeline) = 0;

    // Uploads interleaved float attributes and optional indices before returning.
    virtual std::unique_ptr<Geometry> createGeometry(const GeometryDesc& desc,
        const void* vertices, const void* indices = nullptr) = 0;
    virtual void draw(const Geometry& geometry, std::uint32_t firstVertex, std::uint32_t vertexCount,
        PrimitiveTopology topology = PrimitiveTopology::Triangles) = 0;
    virtual void drawIndexed(const Geometry& geometry, std::uint32_t firstIndex, std::uint32_t indexCount,
        PrimitiveTopology topology = PrimitiveTopology::Triangles) = 0;

    virtual ~RenderContext() = default;

    int windowsWidth = 0;
    int windowsHeight = 0;

};


NAMESPACE_END

