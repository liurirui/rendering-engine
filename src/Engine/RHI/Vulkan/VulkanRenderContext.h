#pragma once

#include <RHI/RenderContext.h>
#include <vulkan/vulkan.h>
#include <functional>

NAMESPACE_START

struct VulkanGraphicsPipelineCacheStats {
    std::uint64_t created = 0;
    std::uint64_t reused = 0;
};

struct VulkanGraphicsDescriptorCacheStats {
    std::uint64_t created = 0;
    std::uint64_t reused = 0;
};

// 供设备线程上的窗口宿主借用。句柄寿命受 VulkanRenderContext 约束。
struct VulkanWindowDevice {
    VkInstance instance;
    VkPhysicalDevice physicalDevice;
    VkDevice device;
    VkQueue graphicsQueue;
    std::uint32_t queueFamily;
};

struct VulkanWindowAttachment {
    VkFormat format;
    std::uint32_t minimumImages;
    std::uint32_t imageCount;
    bool readbackSupported;
    // 交换链建立时的表面上限，零表示没有上限。
    std::uint32_t maximumImages = 0;
};

enum class VulkanWindowColorPreference { Default, Srgb };

struct VulkanWindowPixels {
    std::uint32_t width, height;
    VkFormat attachmentFormat;
    // 保留呈现编码，从窗口左上角开始按行紧排 RGB8。
    std::vector<std::uint8_t> rgb;
};

class VulkanRenderContext : public RenderContext {
public:
    RenderBackend backend() const override { return RenderBackend::Vulkan; }
    std::unique_ptr<FrameGpuTimer> createFrameGpuTimer() override;
    std::unique_ptr<FrameGpuTimer> createPassGpuTimer() override;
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
    VulkanWindowDevice windowDevice() const;
    VulkanWindowAttachment windowAttachment() const;
    void setVSync(bool enabled);
    // 零采用默认交换链数量。非零请求会按当前表面能力收敛。
    void requestWindowImageCount(std::uint32_t minimum);
    VkPresentModeKHR windowPresentMode() const;
    std::vector<VkPresentModeKHR> windowPresentModes() const;
    // 诊断入口。只为请求读回的交换链增加传输用途，可优先选择 sRGB 颜色附件。
    void enableWindowReadback(VulkanWindowColorPreference color = VulkanWindowColorPreference::Default);
    bool recordWindowReadback();
    std::optional<VulkanWindowPixels> takeWindowReadback();
    // 只在交换链颜色附件的渲染段内向宿主借出命令缓冲。宿主不提交或结束该缓冲。
    VkCommandBuffer windowDrawCommands() const;
    // 成功或次优呈现可用于输入。过期交换链返回 false，下一帧重建。
    bool present();
    void waitIdle();
    // 按上下文累计，包含此前各帧的验证错误。
    unsigned int validationErrors() const;
    // 独立上传仍持有的暂存有效载荷字节，不含分配对齐。
    std::size_t uploadStagingBytes() const;
    // 按渲染上下文累计，记录已创建的图形管线及缓存命中。
    VulkanGraphicsPipelineCacheStats graphicsPipelineCacheStats() const;
    // 按渲染上下文累计，描述符集合只在对应的在录制帧内复用。
    VulkanGraphicsDescriptorCacheStats graphicsDescriptorCacheStats() const;
    // 在帧录制之外同步读取已渲染的 R8、RG16F、RGBA8、RGBA16F 或 RGBA32F 颜色图像。
    // 保留纹理存储编码，整图按纹理行顺序返回。缺失的颜色分量补 0，缺失的 Alpha 补 1。
    glm::vec4 readColorPixel(const Texture2D& texture, std::uint32_t x, std::uint32_t y);
    std::vector<glm::vec4> readColorPixels(const Texture2D& texture);
    // 可选的同步诊断。每帧记录一个计时间隔，在提交后读取。
    bool beginGpuTiming();
    void endGpuTiming();
    bool readGpuMilliseconds(double& milliseconds) const;

    std::unique_ptr<Shader> createShader(const std::string& debugName) override;
    std::optional<ComputeCapabilities> computeCapabilities() const override;
    std::uint32_t maxFragmentStorageBuffers() const override;
    std::size_t maxUniformBlockBytes() const override;
    bool supportsStorageImageFormat(TextureFormat format) const override;
    bool supportsStorageImageFormat(TextureFormat format, TextureKind kind) const override;
    std::unique_ptr<Buffer> createBuffer(const BufferDesc& desc, const void* initialData = nullptr) override;
    std::unique_ptr<ComputePipeline> createComputePipeline(const ComputePipelineDesc& desc) override;
    bool transitionBuffer(const Buffer& buffer, BufferRange range, BufferAccess previous, BufferAccess next) override;
    bool bindFragmentStorageBuffers(const std::vector<StorageBufferBinding>& bindings) override;
    bool dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
        const std::array<std::uint32_t, 3>& groupCount) override;
    bool dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
        const std::array<std::uint32_t, 3>& groupCount, const std::vector<ComputeImageBinding>& images) override;
    bool dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
        const std::array<std::uint32_t, 3>& groupCount, const std::vector<ComputeImageBinding>& images,
        const std::vector<ComputeSampledTextureBinding>& sampledTextures) override;
    bool readBuffer(const Buffer& buffer, BufferRange range, void* destination) override;
    std::unique_ptr<TextureUpload> submitTexture(const TextureDesc& desc, const TextureUpload2D& data) override;
    std::unique_ptr<Texture2D> createTexture(const TextureDesc& desc,
        const TextureUpload2D* initialData = nullptr) override;
    void bindTexture(std::uint32_t slot, const Texture2D* texture, TextureKind kind) override;
    bool bindPassTexture2D(std::uint32_t slot, const Texture2D& texture) override;
    bool bindPassTexture3D(std::uint32_t slot, const Texture2D& texture) override;
    void restorePassTexture2D(std::uint32_t slot) noexcept override;
    void restorePassTexture3D(std::uint32_t slot) noexcept override;
    bool generateMipmaps(const Texture2D& texture) override;
    bool checkErrors(const char* operation) override;
    bool transitionTexture(const Texture2D& texture, TextureAccess access, const TextureSubresourceRange& range) override;
    UpscalerAvailability externalUpscalerAvailability(ExternalUpscalerKind kind) const override;
    std::unique_ptr<ExternalUpscaler> createExternalUpscaler(ExternalUpscalerKind kind) override;
    bool supportsAttachmentSamples(TextureFormat format, TextureUsage usage, std::uint32_t samples) const override;
    bool supportsColorAttachmentBlend(TextureFormat format) const override;
    bool resolveColors(const FrameBufferInfo& source, const FrameBufferInfo& destination) override;
    bool prepareFramebuffer(FrameBufferInfo& framebuffer) override;
    bool beginRendering(FrameBufferInfo& framebuffer) override;
    void endRendering() override;
    void setDepthStencilState(const DepthStencilState& state) override;
    void bindPipeline(GraphicsPipeline& pipeline) override;
    std::unique_ptr<Geometry> createGeometry(const GeometryDesc& desc,
        const void* vertices, const void* indices = nullptr) override;
    std::unique_ptr<Geometry> cloneGeometry(const Geometry& source, const VertexLayout& layout,
        const std::vector<VertexPatch>& patches) override;
    void draw(const Geometry& geometry, std::uint32_t first, std::uint32_t count,
        PrimitiveTopology topology = PrimitiveTopology::Triangles) override;
    void drawIndexed(const Geometry& geometry, std::uint32_t first, std::uint32_t count,
        PrimitiveTopology topology = PrimitiveTopology::Triangles) override;
    bool drawIndirect(const Geometry& geometry, const Buffer& commands, std::size_t offset,
        PrimitiveTopology topology = PrimitiveTopology::Triangles) override;

private:
    struct State;
    class PendingTexture;
    std::unique_ptr<Texture2D> createTextureImpl(const TextureDesc& desc,
        const TextureUpload2D* upload, PendingTexture* pending);
    bool generateMipmapsImpl(const Texture2D& texture, VkCommandBuffer uploadCommand);
    class TimestampTimer;
    std::unique_ptr<FrameGpuTimer> createTimestampTimer(bool isolatePass);
    class FsrUpscaler;
    class XessUpscaler;
    class DlssUpscaler;
    std::unique_ptr<State> state_;
    std::unique_ptr<ExternalUpscaler> createFsrUpscaler();
    std::unique_ptr<ExternalUpscaler> createXessUpscaler();
    std::unique_ptr<ExternalUpscaler> createDlssUpscaler();
    bool bindPassTexture(std::uint32_t slot, const Texture2D& texture, TextureKind kind);
    void restorePassTexture(std::uint32_t slot, TextureKind kind) noexcept;
    std::vector<glm::vec4> readColorRegion(const Texture2D& texture, VkOffset2D origin, VkExtent2D extent);
    void submitDraw(const Geometry& geometry, std::uint32_t first, std::uint32_t count,
        PrimitiveTopology topology, bool indexed, VkBuffer indirect = VK_NULL_HANDLE, VkDeviceSize offset = 0);
};

NAMESPACE_END
