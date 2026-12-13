#pragma once

#include "VulkanRenderContext.h"
#include <RHI/FrameUniformAllocator.h>
#include <RHI/Shader.h>
#include <array>
#include <atomic>
#include <map>

NAMESPACE_START

void requireVulkan(VkResult result, const char* operation);
VkFormat vulkanFormat(TextureFormat format);

class VulkanFsrLibrary;
class VulkanXessLibrary;
class VulkanDlssRuntime;

struct VulkanBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
};

struct VulkanRenderContext::State {
    struct Texture;
    struct Mesh;
    struct Program;
    struct Attachments;
    struct BufferResource;
    struct Compute;

    VkInstance instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    std::uint32_t queueFamily = 0;
    std::optional<ComputeCapabilities> compute;
    std::shared_ptr<VulkanFsrLibrary> fsr;
    UpscalerAvailability fsrAvailability = UpscalerAvailability::SdkUnavailable;
    std::shared_ptr<VulkanXessLibrary> xess;
    UpscalerAvailability xessAvailability = UpscalerAvailability::SdkUnavailable;
    std::shared_ptr<VulkanDlssRuntime> dlss;
    UpscalerAvailability dlssAvailability = UpscalerAvailability::SdkUnavailable;
    VkCommandPool commands = VK_NULL_HANDLE;
    VkCommandBuffer frame = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    VkQueryPool timingQueries = VK_NULL_HANDLE;
    std::uint32_t timestampBits = 0;
    double timestampNanoseconds = 0.0;
    bool timingActive = false;
    bool timingFinished = false;
    static constexpr VkDeviceSize uniformCapacity = 16 * 1024 * 1024;
    VulkanBuffer uniforms;
    VulkanBuffer defaultVertexAttribute;
    unsigned char* mappedUniforms = nullptr;
    VkDeviceSize uniformAlignment = 1;
    FrameUniformAllocator uniformAllocator;
    VkDeviceSize uniformRange = 0;
    std::uint32_t vertexLocationLimit = 0;
    std::uint32_t vertexStrideLimit = 0;
    std::uint32_t vertexOffsetLimit = 0;
    std::uint32_t dynamicUniformBindingLimit = 0;
    std::uint32_t stageResourceLimit = 0;

    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    std::vector<std::unique_ptr<Texture>> images;
    std::vector<VkSemaphore> rendered;
    VkFormat swapchainFormat = VK_FORMAT_UNDEFINED;
    std::uint32_t swapchainMinimumImages = 0;
    std::uint32_t surfaceMaximumImages = 0;
    std::uint32_t requestedWindowImages = 0;
    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
    bool vsync = true;
    bool windowReadbackEnabled = false;
    bool windowReadbackSupported = false;
    bool preferSrgbWindow = false;
    bool windowReadbackPresented = false;
    VulkanBuffer windowReadback;
    std::shared_ptr<FrameSubmission> windowReadbackSubmission;
    VkExtent2D readbackExtent{};
    VkFormat readbackFormat = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    int requestedWidth = 0;
    int requestedHeight = 0;
    std::uint32_t imageIndex = 0;
    bool resizePending = true;
    bool recording = false;
    std::shared_ptr<FrameSubmission> frameSubmission;
    bool submitted = false;
    std::size_t uploadStagingBytes = 0;
    bool rendering = false;
    std::atomic<unsigned int> validationErrorCount{0};
    unsigned int frameValidationErrorBaseline = 0;
    std::vector<std::function<void()>> deferred;

    const Attachments* active = nullptr;
    const FrameBufferInfo* activeFramebuffer = nullptr;
    bool presenting = false;
    GraphicsPipeline pipeline;
    VulkanGraphicsPipelineCacheStats graphicsPipelineStats;
    VulkanGraphicsDescriptorCacheStats graphicsDescriptorStats;
    DepthStencilState depth;
    std::array<const Texture*, 32> sampled{};
    std::array<const Texture*, 32> sampledVolumes{};
    auto& textureSlots(TextureKind kind) { return kind == TextureKind::ThreeD ? sampledVolumes : sampled; }
    struct PassTextureBinding {
        std::uint32_t slot;
        const Texture* previous;
        TextureKind kind;
    };
    std::vector<PassTextureBinding> passTextures;
    std::vector<StorageBufferBinding> fragmentStorage;
    std::unique_ptr<Texture2D> fallback;
    std::unique_ptr<Texture2D> cubeFallback;

    State() = default;
    ~State();
    void createSwapchain(int width, int height);
    void destroySwapchain();
    std::uint32_t memoryType(std::uint32_t mask, VkMemoryPropertyFlags flags) const;
    VulkanBuffer createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, const void* data);
    void destroyBuffer(VulkanBuffer buffer);
    // 指定独立围栏时仅等待本次提交，围栏由调用方创建并在返回后销毁。
    void submitUpload(const std::function<void(VkCommandBuffer)>& encode, VkFence completion = VK_NULL_HANDLE);
    bool supportsVertexLayout(const VertexLayout& layout) const;
    void defer(std::function<void()> destroy);
    void collect();
    void loadFsr();
    void loadXess(std::vector<const char*>& instanceExtensions);
    void loadDlss(std::vector<const char*>& instanceExtensions);
    void enableFsrFeatures(VkPhysicalDeviceFeatures& enabled, VkPhysicalDeviceVulkan12Features& vulkan12,
        VkPhysicalDeviceVulkan13Features& vulkan13, bool computeQueue);
    bool enableXessRequirements(std::vector<const char*>& deviceExtensions, void*& features, bool computeQueue);
    bool enableDlssRequirements(std::vector<const char*>& deviceExtensions, VkPhysicalDeviceVulkan12Features& features,
        bool computeQueue);
    void initializeDlss();
    void shutdownDlss();
};

struct VulkanRenderContext::State::Texture final : Texture2D {
    explicit Texture(State& context, const TextureDesc& desc) : Texture2D(desc), owner(context) {}
    ~Texture() override;
    VkImageView view(std::uint32_t mip, std::uint32_t layer);
    VkImageAspectFlags aspects() const;
    std::size_t subresourceIndex(std::uint32_t mip, std::uint32_t layer) const {
        return layer * textureMipCount(desc()) + mip;
    }

    State& owner;
    VkImage image = VK_NULL_HANDLE;
    bool ownsImage = false;
    bool unpublishedUpload = false;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView sampledView = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    std::map<std::size_t, VkImageView> views;
    std::vector<VkImageLayout> layouts;
    std::vector<TextureAccess> storageAccesses;
};

struct VulkanRenderContext::State::Attachments final : FramebufferResource {
    explicit Attachments(State& context) : owner(context) {}
    State& owner;
    VkExtent2D extent{};
    std::vector<VkFormat> colorFormats;
    std::vector<VkImageView> colors;
    VkImageView depth = VK_NULL_HANDLE;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    VkFormat stencilFormat = VK_FORMAT_UNDEFINED;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
};

struct VulkanRenderContext::State::Mesh final : Geometry {
    // 顶点补丁不改变索引。最后一个版本释放时，索引仍按正常帧资源延迟回收。
    struct IndexBuffer {
        IndexBuffer(State& context, VkDeviceSize size, const void* data)
            : owner(context), native(context.createBuffer(size, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, data)) {}
        IndexBuffer(const IndexBuffer&) = delete;
        IndexBuffer& operator=(const IndexBuffer&) = delete;
        ~IndexBuffer() { owner.destroyBuffer(native); }
        State& owner;
        VulkanBuffer native;
    };

    explicit Mesh(State& context) : owner(context) {}
    ~Mesh() override { if (vertices.buffer) owner.destroyBuffer(vertices); }
    State& owner;
    GeometryDesc desc;
    VulkanBuffer vertices;
    std::shared_ptr<const IndexBuffer> indices;
};

struct VulkanRenderContext::State::BufferResource final : Buffer {
    BufferResource(State& context, const BufferDesc& desc) : Buffer(desc), owner(context) {}
    ~BufferResource() override { if (native.buffer) owner.destroyBuffer(native); }

    State& owner;
    VulkanBuffer native;
};

inline VkFormat attributeFormat(VertexFormat format, std::uint32_t components) {
    if (format == VertexFormat::UInt16) return components == 4 ? VK_FORMAT_R16G16B16A16_UINT : VK_FORMAT_UNDEFINED;
    if (format == VertexFormat::UNorm8) return components == 4 ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_UNDEFINED;
    if (format != VertexFormat::Float32) return VK_FORMAT_UNDEFINED;
    switch (components) {
    case 1: return VK_FORMAT_R32_SFLOAT;
    case 2: return VK_FORMAT_R32G32_SFLOAT;
    case 3: return VK_FORMAT_R32G32B32_SFLOAT;
    case 4: return VK_FORMAT_R32G32B32A32_SFLOAT;
    default: return VK_FORMAT_UNDEFINED;
    }
}

NAMESPACE_END
