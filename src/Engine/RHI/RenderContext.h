#pragma once

#include<Base/Constants.h>
#include <RHI/Geometry.h>
#include <RHI/ComputePipeline.h>
#include <RHI/ExternalUpscaler.h>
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
    Clear
};

// Discard 允许后端丢弃附件内容，后续读取前必须重新写入。
enum class AttachmentStoreAction { Store, Discard };

struct ColorAttachment {
    unsigned int attachment = 0;
    Texture2D* texture = nullptr;
    TextureSubresource subresource;
    AttachmentAction action = AttachmentAction::Clear;
    glm::vec4 clearColor;
    AttachmentStoreAction storeAction = AttachmentStoreAction::Store;
};

struct DepthStencilAttachment {
    unsigned int attachment = 0;
    Texture2D* texture = nullptr;
    TextureSubresource subresource;
    AttachmentAction action = AttachmentAction::Clear;
    double depthClearValue = 1.0;
    uint32_t stencilClearValue = 0;
    bool useStencil = true;
    AttachmentStoreAction storeAction = AttachmentStoreAction::Store;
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
    bool writeColor = true;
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
    // 准备完成后附件绑定固定，须更换描述符才能更换附件。
    std::vector<ColorAttachment> colorAttachments;
    DepthStencilAttachment depthStencilAttachment;
    std::unique_ptr<FramebufferResource> resource;
    // 宽高为零时，从偏移位置一直覆盖到附件边缘。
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
        if (!isLinearColorFormat(a.format) || !validTextureSamples(a, false) || !validTextureSamples(b, false) ||
            a.format != b.format || a.width != b.width || a.height != b.height ||
            !hasUsage(a.usage, TextureUsage::ResolveSource) ||
            !hasUsage(b.usage, TextureUsage::ResolveDestination)) return false;
        // 此次解析只写入各目标的第 0 个 mip 层级和第 0 个数组层。
        for (std::size_t previous = 0; previous < index; ++previous) {
            if (destination.colorAttachments[previous].texture == dst.texture) return false;
        }
    }
    return true;
}

struct RenderDeviceInfo {
    std::string deviceName;
    // 当前 OpenGL 上下文的版本，或所选 Vulkan 物理设备声明的版本。
    std::uint32_t apiMajor = 0;
    std::uint32_t apiMinor = 0;
    std::string driverDescription;
    // 设备级上限，具体格式、用途和实现可能进一步限制取值。零表示未报告。
    std::uint32_t maxTexture2DDimension = 0;
    std::uint32_t maxSimultaneousColorOutputs = 0;
    // 设备原生诊断数据，缺值表示无法查询相应上限。
    std::optional<ComputeWorkGroupLimits> computeWorkGroups;
    bool independentColorWrites = false;
};

// 在渲染线程读取。后端仅在该批命令成功进入队列时置位，GPU 完成由 fence 单独跟踪。
struct FrameSubmission {
    bool submitted = false;
};

enum class RenderBackend { Unknown, OpenGL, Vulkan };

struct FrameGpuTime {
    std::uint64_t tag = 0;
    double milliseconds = 0.0;
};

// 只在渲染线程使用，生命周期不得超过 RenderContext。开始和结束均在渲染阶段之外调用。
class FrameGpuTimer {
public:
    virtual ~FrameGpuTimer() = default;
    // 只有开始成功后才调用 end。没有可用槽位时跳过测量。
    virtual bool begin(std::uint64_t tag) = 0;
    virtual void end(bool keepSample) = 0;
    // 仅取出已完成的样本，不等待 GPU。标签由调用方提供。
    virtual std::optional<FrameGpuTime> poll() = 0;
};

class FrameTimingScope {
public:
    FrameTimingScope(FrameGpuTimer* timer, std::uint64_t tag) : timer_(timer && timer->begin(tag) ? timer : nullptr) {}
    FrameTimingScope(const FrameTimingScope&) = delete;
    FrameTimingScope& operator=(const FrameTimingScope&) = delete;
    ~FrameTimingScope() { finish(false); }

    void finish(bool keepSample) {
        if (!timer_) return;
        timer_->end(keepSample);
        timer_ = nullptr;
    }

private:
    FrameGpuTimer* timer_;
};

// 设备线程独占。调用方在上下文销毁前释放凭据。未完成时析构可能等待本次提交。
class TextureUpload {
public:
    explicit TextureUpload(std::unique_ptr<Texture2D> texture) : texture_(std::move(texture)) {}
    virtual ~TextureUpload() = default;
    // 就绪表示同一设备后续命令可采样，查询设备错误时抛出异常。
    virtual bool ready() const { return true; }
    // 查询抛错后，仅确认设备丢失时允许直接销毁仍在途的凭据。
    virtual bool deviceLost() const noexcept { return false; }
    // 紧排像素有效字节，不包含行尾填充和设备分配对齐。
    virtual std::size_t stagingBytes() const noexcept { return 0; }
    // 未就绪或已领取时返回空，查询错误与 ready 相同。
    std::unique_ptr<Texture2D> take() { return ready() ? std::move(texture_) : nullptr; }
protected:
    std::unique_ptr<Texture2D> texture_;
};

class RenderContext
{

public:
    virtual RenderBackend backend() const { return RenderBackend::Unknown; }
    virtual std::unique_ptr<FrameGpuTimer> createFrameGpuTimer() { return {}; }
    // 计时区间与同队列前后的 GPU 工作隔开。实现可为诊断在区间边界加入执行依赖。
    virtual std::unique_ptr<FrameGpuTimer> createPassGpuTimer() { return {}; }
    virtual std::optional<ComputeCapabilities> computeCapabilities() const { return std::nullopt; }
    virtual std::uint32_t maxFragmentStorageBuffers() const { return 0; }
    virtual std::size_t maxUniformBlockBytes() const { return 0; }
    virtual bool supportsStorageImageFormat(TextureFormat) const { return false; }
    virtual bool supportsStorageImageFormat(TextureFormat format, TextureKind kind) const {
        return kind == TextureKind::TwoD && supportsStorageImageFormat(format);
    }

    // initialData 非空时指向 byteSize 字节，函数返回后即可释放。资源生命周期不得超过当前上下文。
    virtual std::unique_ptr<Buffer> createBuffer(const BufferDesc&, const void* = nullptr) { return {}; }
    virtual std::unique_ptr<ComputePipeline> createComputePipeline(const ComputePipelineDesc&) { return {}; }
    // 调用方声明同一范围的前后访问。barrier 与 dispatch 均须在图形渲染阶段之外录制。
    virtual bool transitionBuffer(const Buffer&, BufferRange, BufferAccess, BufferAccess) { return false; }
    // 当前图形阶段中覆盖列出的只读片元存储槽。先在阶段外转换为 FragmentStorageRead。
    // 后端在阶段结束时释放借用并恢复宿主绑定；范围和原始槽号与 GLSL layout 一致。
    virtual bool bindFragmentStorageBuffers(const std::vector<StorageBufferBinding>&) { return false; }
    // 每次提供管线声明的所有绑定。带延迟提交的后端要求已开始命令录制。
    virtual bool dispatch(const ComputePipeline&, const std::vector<ComputeBufferBinding>&,
        const std::array<std::uint32_t, 3>&) { return false; }
    // 每项图像绑定选择一个 mip 视图。调用方在派发前声明相应的存储访问。
    virtual bool dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
        const std::array<std::uint32_t, 3>& groupCount, const std::vector<ComputeImageBinding>& images) {
        return images.empty() && dispatch(pipeline, buffers, groupCount);
    }
    // 采样绑定覆盖整张二维纹理。先为所有 mip 转换 ShaderSample，同一纹理不可同时绑定为存储图像。
    virtual bool dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
        const std::array<std::uint32_t, 3>& groupCount, const std::vector<ComputeImageBinding>& images,
        const std::vector<ComputeSampledTextureBinding>& sampledTextures) {
        return sampledTextures.empty() && dispatch(pipeline, buffers, groupCount, images);
    }
    // 先录制 HostRead 转换并提交，再同步读回；destination 容量至少为 range.byteSize。
    virtual bool readBuffer(const Buffer&, BufferRange, void*) { return false; }

    // 诊断快照。后端设备尚未就绪时可能无数据。
    virtual std::optional<RenderDeviceInfo> deviceInfo() const { return std::nullopt; }

    // 延迟提交后端返回当前录制批次的只读凭据；即时提交后端返回空指针。
    virtual std::shared_ptr<const FrameSubmission> recordingSubmission() const { return {}; }

    // 进入一个视图的图形参数录制。后端按自己的提交边界回收先前的上传区间。
    virtual void beginViewParameters() {}

    // 在一次渲染阶段内连续提交网格。期间只经本上下文操作绘制状态，不穿插宿主原生命令。
    // 允许后端在最外层作用域退出时统一归还绑定。单独调用 draw 仍按次归还。
    class MeshDrawScope {
    public:
        explicit MeshDrawScope(RenderContext& context) : context_(context) { context_.beginMeshDraws(); }
        ~MeshDrawScope() { context_.endMeshDraws(); }
        MeshDrawScope(const MeshDrawScope&) = delete;
        MeshDrawScope& operator=(const MeshDrawScope&) = delete;
    private:
        RenderContext& context_;
    };

    // 编译源代码前先创建后端程序对象。
    virtual std::unique_ptr<Shader> createShader(const std::string& debugName) = 0;

    // 成功时返回由调用方持有的资源。调用结束后即可释放 initialData。
    virtual std::unique_ptr<Texture2D> createTexture(const TextureDesc& desc,
        const TextureUpload2D* initialData = nullptr) = 0;
    // 返回前复制初始像素。默认实现依赖同一上下文内的命令顺序。
    // 输入或设备拒绝时返回空，主机分配等异常可向上传播。失败不会交付部分凭据。
    virtual std::unique_ptr<TextureUpload> submitTexture(const TextureDesc& desc, const TextureUpload2D& data) {
        auto texture = createTexture(desc, &data);
        return texture ? std::make_unique<TextureUpload>(std::move(texture)) : nullptr;
    }
    std::unique_ptr<Texture2D> createTexture2D(const TextureDesc& desc, const TextureUpload2D* initialData = nullptr) {
        return createTexture(desc, initialData);
    }
    virtual void bindTexture(std::uint32_t slot, const Texture2D* texture, TextureKind kind) = 0;
    void bindTexture2D(std::uint32_t slot, const Texture2D* texture) { bindTexture(slot, texture, TextureKind::TwoD); }
    // 仅在已开始的渲染阶段中临时绑定采样纹理。结束阶段时恢复槽位原绑定。
    // 调用方准备采样状态，并让纹理和原绑定资源存活至阶段结束。失败时保留槽位原绑定。
    virtual bool bindPassTexture2D(std::uint32_t, const Texture2D&) { return false; }
    virtual bool bindPassTexture3D(std::uint32_t, const Texture2D&) { return false; }
    // 提前恢复本阶段在该槽位的原绑定。无临时绑定时可直接调用。
    virtual void restorePassTexture2D(std::uint32_t) noexcept {}
    virtual void restorePassTexture3D(std::uint32_t) noexcept {}
    virtual bool generateMipmaps(const Texture2D& texture) = 0;
    virtual bool checkErrors(const char* operation) = 0;
    virtual bool transitionTexture(const Texture2D&, TextureAccess, const TextureSubresourceRange&) { return true; }
    virtual UpscalerAvailability externalUpscalerAvailability(ExternalUpscalerKind) const {
        return UpscalerAvailability::BackendUnsupported;
    }
    virtual std::unique_ptr<ExternalUpscaler> createExternalUpscaler(ExternalUpscalerKind) { return {}; }
    virtual bool supportsAttachmentSamples(TextureFormat, TextureUsage, std::uint32_t samples) const {
        return samples == 1;
    }
    virtual bool supportsColorAttachmentBlend(TextureFormat) const { return false; }
    // 将匹配且尺寸相同的完整线性颜色附件分别解析到独立的单采样目标。
    // 先准备源和目标帧缓冲。结束源渲染阶段后，分别将颜色附件转换为
    // ResolveSource 或 ResolveDestination 状态。解析须在渲染阶段之外调用，
    // Vulkan 后端还要求当前帧处于录制状态。
    // 仅在整组解析命令录制成功后，调用方才可发布目标纹理。
    virtual bool resolveColors(const FrameBufferInfo&, const FrameBufferInfo&) { return false; }
    // 可选的整组解析。颜色按覆盖率合成，深度取后端选择的代表样本，不对几何边界两侧的深度做算术平均。
    // 深度附件也必须声明解析用途。任一附件失败时整组结果均不可发布。
    virtual bool supportsDepthResolve(TextureFormat) const { return false; }
    virtual bool resolveColorsAndDepth(const FrameBufferInfo&, const FrameBufferInfo&) { return false; }

    // 准备帧缓冲时保留附件内容和调用方当前绑定的帧缓冲。
    virtual bool prepareFramebuffer(FrameBufferInfo& fbo) = 0;
    // 失败时保持原帧缓冲绑定，且保留全部附件内容。
    virtual bool beginRendering(FrameBufferInfo& fbo) = 0;

    virtual void endRendering() = 0;

    virtual void setDepthStencilState(const DepthStencilState& depthStencilState) = 0;

    virtual void bindPipeline(GraphicsPipeline & pipeline) = 0;

    // 返回前完成交错顶点属性及可选索引的上传。无效布局返回空，格式要求见 VertexFormat。
    virtual std::unique_ptr<Geometry> createGeometry(const GeometryDesc& desc,
        const void* vertices, const void* indices = nullptr) = 0;
    // 设备线程从本上下文的几何创建独立版本。沿用索引及四字节对齐的原步长，可启用预留属性。
    // 只上传已合并的非空顶点段。实现不支持、参数无效或设备操作失败时返回空，源几何保持不变。
    virtual std::unique_ptr<Geometry> cloneGeometry(const Geometry&, const VertexLayout&,
        const std::vector<VertexPatch>&) { return {}; }

    // 直接绘制在发出命令前检查顶点输入，布局失配抛出 std::invalid_argument，间接绘制返回 false。设备执行错误由 checkErrors 报告。
    virtual void draw(const Geometry& geometry, std::uint32_t firstVertex, std::uint32_t vertexCount,
        PrimitiveTopology topology = PrimitiveTopology::Triangles) = 0;
    virtual void drawIndexed(const Geometry& geometry, std::uint32_t firstIndex, std::uint32_t indexCount,
        PrimitiveTopology topology = PrimitiveTopology::Triangles) = 0;
    // 索引范围按元素计。返回 false 表示未提交，调用方可改用逐物绘制。
    virtual bool drawIndexedInstanced(const Geometry&, std::uint32_t firstIndex, std::uint32_t indexCount,
        std::uint32_t instances, PrimitiveTopology = PrimitiveTopology::Triangles) { return false; }
    virtual bool supportsInstanceStream() const { return false; }
    // 每个实例前进一条记录，位置不能与几何属性重叠。记录只借用到本次调用返回。
    virtual bool drawInstanceStream(const Geometry&, const VertexLayout&, const void* records,
        std::size_t bytes, std::uint32_t count) { return false; }
    // 在图形阶段读取一条非索引命令。offset 按字节计，调用方负责先转换为 IndirectRead 并产生有效的顶点范围。
    virtual bool drawIndirect(const Geometry&, const Buffer&, std::size_t,
        PrimitiveTopology = PrimitiveTopology::Triangles) { return false; }

    virtual ~RenderContext() = default;

    int windowsWidth = 0;
    int windowsHeight = 0;

private:
    virtual void beginMeshDraws() {}
    virtual void endMeshDraws() noexcept {}
};


NAMESPACE_END

