#pragma once

#include <RHI/RenderContext.h>
#include <vulkan/vulkan.h>
#include <functional>

NAMESPACE_START

class VulkanRenderContext final : public RenderContext {
public:
    RenderBackend backend() const override { return RenderBackend::Vulkan; }
    std::unique_ptr<FrameGpuTimer> createFrameGpuTimer() override;
    VulkanRenderContext();
    ~VulkanRenderContext() override;
    std::optional<RenderDeviceInfo> deviceInfo() const override;
    VulkanRenderContext(const VulkanRenderContext&) = delete;
    VulkanRenderContext& operator=(const VulkanRenderContext&) = delete;

    void initialize(const std::vector<const char*>& instanceExtensions,
        const std::function<VkResult(VkInstance, VkSurfaceKHR*)>& createSurface, bool validation);
    bool beginFrame(int width, int height);
    std::shared_ptr<const FrameSubmission> recordingSubmission() const override;
    Texture2D& backbuffer();
    void present();
    void waitIdle();
    // 按上下文累计，包含此前各帧的验证错误。
    unsigned int validationErrors() const;
    // 同步读取已渲染的 RGBA8、RGBA16F 或 RGBA32F 图像以供诊断。
    // 在帧录制之外读取，返回值保留图像存储时的编码。
    glm::vec4 readColorPixel(const Texture2D& texture, std::uint32_t x, std::uint32_t y);
    // 可选的同步诊断。每帧记录一个计时间隔，在提交后读取。
    bool beginGpuTiming();
    void endGpuTiming();
    bool readGpuMilliseconds(double& milliseconds) const;

    std::unique_ptr<Shader> createShader(const std::string& debugName) override;
    std::optional<ComputeCapabilities> computeCapabilities() const override;
    bool supportsStorageImageFormat(TextureFormat format) const override;
    std::unique_ptr<Buffer> createBuffer(const BufferDesc& desc, const void* initialData = nullptr) override;
    std::unique_ptr<ComputePipeline> createComputePipeline(const ComputePipelineDesc& desc) override;
    bool transitionBuffer(const Buffer& buffer, BufferRange range, BufferAccess previous, BufferAccess next) override;
    bool dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
        const std::array<std::uint32_t, 3>& groupCount) override;
    bool dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
        const std::array<std::uint32_t, 3>& groupCount, const std::vector<ComputeImageBinding>& images) override;
    bool readBuffer(const Buffer& buffer, BufferRange range, void* destination) override;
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
    bool drawIndirect(const Geometry& geometry, const Buffer& commands, std::size_t offset,
        PrimitiveTopology topology = PrimitiveTopology::Triangles) override;

private:
    struct State;
    class TimestampTimer;
    std::unique_ptr<State> state_;
    void submitDraw(const Geometry& geometry, std::uint32_t first, std::uint32_t count,
        PrimitiveTopology topology, bool indexed, VkBuffer indirect = VK_NULL_HANDLE, VkDeviceSize offset = 0);
};

NAMESPACE_END
