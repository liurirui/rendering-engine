#pragma once

#include "../RenderContext.h"
#include <RHI/DrawStatistics.h>
#include <RHI/MemoryStats.h>
#include <RHI/FrameUniformAllocator.h>

NAMESPACE_START

class OpenGLShader;

class OpenGLRenderContext : public RenderContext
{
public:
    // 仅在需要统计时启用，区间可覆盖多个渲染阶段和宿主最后的屏幕绘制。
    void beginDrawStatistics() { counter_.emplace(); }
    DrawStatistics endDrawStatistics() {
        auto result = counter_ ? counter_->stats() : DrawStatistics{};
        counter_.reset();
        return result;
    }
    // 在渲染阶段之间复制单采样二维附件的基级。返回值独占存储，可跨源目标重建使用。
    std::unique_ptr<Texture2D> copyPreview(const Texture2D& source);
    DeviceMemoryStats memoryStats() const { return memory_; }
    ~OpenGLRenderContext() override;
    void beginViewParameters() override;
    RenderBackend backend() const override { return RenderBackend::OpenGL; }
    std::unique_ptr<FrameGpuTimer> createFrameGpuTimer() override;
    std::unique_ptr<FrameGpuTimer> createPassGpuTimer() override { return createFrameGpuTimer(); }
    std::optional<RenderDeviceInfo> deviceInfo() const override;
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

    std::unique_ptr<Shader> createShader(const std::string& debugName) override;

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
    bool supportsAttachmentSamples(TextureFormat format, TextureUsage usage, std::uint32_t samples) const override;
    bool supportsColorAttachmentBlend(TextureFormat format) const override;
    bool resolveColors(const FrameBufferInfo& source, const FrameBufferInfo& destination) override;
    bool supportsDepthResolve(TextureFormat format) const override;
    bool resolveColorsAndDepth(const FrameBufferInfo& source, const FrameBufferInfo& destination) override;

    bool prepareFramebuffer(FrameBufferInfo& fbo) override;
    bool beginRendering(FrameBufferInfo& fbo) override;

    virtual void endRendering() override;

    std::unique_ptr<Geometry> createGeometry(const GeometryDesc& desc,
        const void* vertices, const void* indices = nullptr) override;
    std::unique_ptr<Geometry> cloneGeometry(const Geometry& source, const VertexLayout& layout,
        const std::vector<VertexPatch>& patches) override;
    void draw(const Geometry& geometry, std::uint32_t firstVertex, std::uint32_t vertexCount,
        PrimitiveTopology topology = PrimitiveTopology::Triangles) override;
    void drawIndexed(const Geometry& geometry, std::uint32_t firstIndex, std::uint32_t indexCount,
        PrimitiveTopology topology = PrimitiveTopology::Triangles) override;
    bool drawIndexedInstanced(const Geometry& geometry, std::uint32_t firstIndex, std::uint32_t indexCount,
        std::uint32_t instances, PrimitiveTopology topology = PrimitiveTopology::Triangles) override;
    bool supportsInstanceStream() const override { return true; }
    bool drawInstanceStream(const Geometry&, const VertexLayout&, const void*, std::size_t, std::uint32_t) override;
    bool drawIndirect(const Geometry& geometry, const Buffer& commands, std::size_t offset,
        PrimitiveTopology topology = PrimitiveTopology::Triangles) override;

    virtual void setDepthStencilState(const DepthStencilState& depthStencilState) override;

    virtual void bindPipeline(GraphicsPipeline& pipeline) override;

private:
    bool resolveFramebuffer(const FrameBufferInfo& source, const FrameBufferInfo& destination, bool includeDepth);
    friend class OpenGLShader;
    DeviceMemoryStats memory_;
    StorageCharge uniformStorage_;
    std::optional<DrawCounter> counter_;
    void recordDraw(PrimitiveTopology topology, bool indexed, unsigned count, bool indirect = false, unsigned instances = 1);
    bool bindDrawParameters(const VertexLayout& layout);
    void restoreUniformSlots();
    void restoreDrawParameters() { if (!meshDrawDepth_) restoreUniformSlots(); }
    void beginMeshDraws() override;
    void endMeshDraws() noexcept override;
    unsigned meshDrawDepth_ = 0;
    bool meshProgramBound_ = false;
    int previousVertexArray_ = 0;
    class Texture;
    unsigned int textureName(const Texture2D* texture, TextureUsage requiredUsage) const;
    static unsigned int imageNativeFormat(TextureFormat format);
    unsigned int bufferName(const Buffer& buffer) const;

    // 借用当前程序做顶点输入和参数校验。着色器销毁时会解除关联。
    const OpenGLShader* activeShader_ = nullptr;
    unsigned int uniformBuffer_ = 0;
    std::size_t uniformAlignment_ = 0;
    std::size_t uniformCapacity_ = 0;
    // glBufferData 会替换整个存储。以代数区分同一缓冲对象的不同存储，零表示尚未上传。
    std::uint64_t uniformStorageGeneration_ = 0;
    bool uniformStorageNeedsRefresh_ = true;
    FrameUniformAllocator uniformAllocator_;
    bool drawParameterUploadFailed_ = false;
    struct UniformBinding {
        bool needsUpload = true;
        std::size_t offset = 0;
    };
    // 上传计划按程序块的顺序排列，宿主状态则按真实绑定槽保存，跨程序时两者并不一一对应。
    struct UniformSlot {
        unsigned int slot = 0;
        unsigned int previousName = 0;
        std::int64_t previousStart = 0;
        std::int64_t previousSize = 0;
        std::size_t boundOffset = 0, boundSize = 0;
    };
    void bindUniformRange(unsigned slot, std::size_t offset, std::size_t size);
    std::vector<UniformSlot> uniformSlots_;
    std::vector<UniformBinding> uniformBindings_;
    unsigned int previousUniformBuffer_ = 0;

    struct FragmentStorageBinding {
        std::uint32_t slot = 0;
        std::uint32_t previousName = 0;
        std::int64_t previousOffset = 0;
        std::int64_t previousSize = 0;
        std::size_t byteSize = 0;
    };
    static void restoreFragmentStorageBindings(const std::vector<FragmentStorageBinding>& bindings);

    struct PassTextureBinding {
        std::uint32_t slot;
        unsigned int target;
        unsigned int previousName;
    };
    bool bindPassTexture(std::uint32_t slot, const Texture2D& texture, TextureKind kind);
    void restorePassTexture(std::uint32_t slot, TextureKind kind) noexcept;

    void restoreColorWrites();
    std::vector<unsigned int> maskedColorWrites_;

    struct PassState {
        std::vector<unsigned int> maskedColorWrites;
        RenderArea area;
        std::vector<unsigned int> discardAttachments;
        std::vector<FragmentStorageBinding> fragmentStorage;
        std::vector<PassTextureBinding> textures;
        int drawFramebuffer = 0;
        int readFramebuffer = 0;
        int viewport[4]{};
        int scissor[4]{};
        bool scissorEnabled = false;
        bool multisample = false;
        bool multisampledTarget = false;
        bool sampleMask = false;
        bool sampleCoverage = false;
        bool alphaToCoverage = false;
        bool alphaToOne = false;
        bool sampleShading = false;
        bool depthTest = false;
        bool depthWrite = false;
        bool cull = false;
        int cullMode = 0;
        int frontFace = 0;
        bool depthBias = false;
        float depthBiasSlope = 0.0f;
        float depthBiasConstant = 0.0f;
    };
    std::vector<PassState> passStates_;
};


NAMESPACE_END

