#pragma once

#include <RHI/RenderContext.h>
#include <vulkan/vulkan.h>
#include <functional>

NAMESPACE_START

class VulkanRenderContext final : public RenderContext {
public:
    VulkanRenderContext();
    ~VulkanRenderContext() override;
    std::optional<RenderDeviceInfo> deviceInfo() const override;
    VulkanRenderContext(const VulkanRenderContext&) = delete;
    VulkanRenderContext& operator=(const VulkanRenderContext&) = delete;

    void initialize(const std::vector<const char*>& instanceExtensions,
        const std::function<VkResult(VkInstance, VkSurfaceKHR*)>& createSurface, bool validation);
    bool beginFrame(int width, int height);
    Texture2D& backbuffer();
    void present();
    void waitIdle();
    // Cumulative for this context, including validation errors from past frames.
    unsigned int validationErrors() const;
    // Synchronous diagnostics for a rendered RGBA8, RGBA16F or RGBA32F image.
    // Values are returned in the stored encoding, outside frame recording.
    glm::vec4 readColorPixel(const Texture2D& texture, std::uint32_t x, std::uint32_t y);
    // Optional synchronous diagnostics. Record one interval per frame and read it after submission.
    bool beginGpuTiming();
    void endGpuTiming();
    bool readGpuMilliseconds(double& milliseconds) const;

    std::unique_ptr<Shader> createShader(const std::string& debugName) override;
    std::unique_ptr<Texture2D> createTexture(const TextureDesc& desc,
        const TextureUpload2D* initialData = nullptr) override;
    void bindTexture(std::uint32_t slot, const Texture2D* texture, TextureKind kind) override;
    bool generateMipmaps(const Texture2D& texture) override;
    bool checkErrors(const char* operation) override;
    bool transitionTexture(const Texture2D& texture, TextureAccess access, const TextureSubresourceRange& range) override;
    bool supportsAttachmentSamples(TextureFormat format, TextureUsage usage, std::uint32_t samples) const override;
    bool resolveColors(const FrameBufferInfo& source, const FrameBufferInfo& destination) override;
    bool prepareFramebuffer(FrameBufferInfo& framebuffer) override;
    bool beginRendering(FrameBufferInfo& framebuffer) override;
    void endRendering() override;
    void setDepthStencilState(const DepthStencilState& state) override;
    void bindPipeline(GraphicsPipeline& pipeline) override;
    std::unique_ptr<Geometry> createGeometry(const GeometryDesc& desc,
        const void* vertices, const void* indices = nullptr) override;
    void draw(const Geometry& geometry, std::uint32_t first, std::uint32_t count,
        PrimitiveTopology topology = PrimitiveTopology::Triangles) override;
    void drawIndexed(const Geometry& geometry, std::uint32_t first, std::uint32_t count,
        PrimitiveTopology topology = PrimitiveTopology::Triangles) override;

private:
    struct State;
    std::unique_ptr<State> state_;
    void submitDraw(const Geometry& geometry, std::uint32_t first, std::uint32_t count,
        PrimitiveTopology topology, bool indexed);
};

NAMESPACE_END
