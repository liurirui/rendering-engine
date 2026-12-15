#pragma once

#include "RenderGraphPass.h"
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <type_traits>
#include <vector>

namespace realtimerenderingengine {
class FrameGpuTimer;
class GraphProfiler;
struct GraphSnapshot;
class RenderTargetPool;
}

class RenderGraph {
public:
    struct Stats {
        std::size_t passCount = 0;
        std::size_t skippedPassCount = 0;
        std::size_t failedPassCount = 0;
        std::size_t resourceCount = 0;
        std::size_t importedResourceCount = 0;
        std::size_t transientResourceCount = 0;
        std::size_t transientAllocationCount = 0;
        std::size_t culledPassCount = 0;
    };

    explicit RenderGraph(realtimerenderingengine::RenderTargetPool* transientPool = nullptr);
    ~RenderGraph();
    RenderGraph(const RenderGraph&) = delete;
    RenderGraph& operator=(const RenderGraph&) = delete;

    // 分配或录制前验证并排序；就绪的 Pass 优先选择登记顺序靠前的项。
    // 返回 false 表示渲染图无效。各阶段的执行结果另记在 Stats 中。
    bool execute(realtimerenderingengine::RenderContext* context);
    struct PassGpuTiming {
        std::string_view pass;
        realtimerenderingengine::FrameGpuTimer* timer = nullptr;
        std::uint64_t tag = 0;
        std::function<bool()> keepSample; // 同一命令阶段有多个执行分支时，按实际分支确认本次样本。
    };
    // 仅运行可能影响导出或显式副作用的阶段；所有候选和可选输入都参与依赖。
    // 可选计时器借用至本次执行结束，仅保留指定阶段成功录制的计时。
    bool executeForOutputs(realtimerenderingengine::RenderContext* context,
        const std::vector<PassGpuTiming>& timings = {}, realtimerenderingengine::GraphProfiler* profiler = nullptr);
    struct MissingInput {
        std::string pass;
        std::string resource;
        realtimerenderingengine::TextureSubresource firstMissing;
        std::optional<realtimerenderingengine::BufferRange> firstMissingBytes;
    };
    struct InputReport {
        bool validOrder = false;
        std::vector<MissingInput> missing;
    };
    // 检查整张声明图，只报告必读输入中没有可能来源的子资源。运行时结果仍由回调决定。
    InputReport inspectRequiredInputs() const;
    bool wasWritten(RenderGraphResourceHandle handle,
        const realtimerenderingengine::TextureSubresourceRange& range = {}) const;
    const Stats& stats() const { return stats_; }
    void clear();

    // 已初始化的外部资源（如帧历史）在本图首次写入前即可读取。
    // 再次导入已分配的瞬态视图会返回原句柄，并保留其就绪状态。
    RenderGraphResourceHandle importTexture(const char* name, const realtimerenderingengine::Texture2D& texture,
        bool initialized = false);
    // 重复声明同一外部纹理时，合并各次声明覆盖的 mip 层级和数组层范围。
    RenderGraphResourceHandle importInitializedTexture(const char* name, const realtimerenderingengine::Texture2D& texture,
        const realtimerenderingengine::TextureSubresourceRange& range = {});
    // 调用方持有缓冲区。无初始范围声明的字节既无可读内容，也无前序访问。
    RenderGraphResourceHandle importBuffer(const char* name, const realtimerenderingengine::Buffer& buffer);
    // 可以分别声明各段的前序访问与内容有效性。重叠声明必须使用相同的前序访问。
    RenderGraphResourceHandle importBuffer(const char* name, const realtimerenderingengine::Buffer& buffer,
        realtimerenderingengine::BufferRange range, realtimerenderingengine::BufferAccess previous, bool initialized = true);
    // 句柄对应第 0 个颜色附件，向资源池借用的是整个渲染目标。
    RenderGraphResourceHandle createTransientRenderTarget(const char* name, const RenderGraphTextureDesc& desc);
    // 各纹理的内容相互独立，属于同一帧缓冲的视图共用一次资源池借用。
    RenderGraphFramebufferViews createTransientFramebuffer(const char* name,
        const realtimerenderingengine::RenderTargetDesc& desc);
    realtimerenderingengine::RenderTarget* framebufferTarget(RenderGraphFramebufferHandle handle);
    realtimerenderingengine::RenderTarget* getRenderTarget(RenderGraphResourceHandle handle);
    const realtimerenderingengine::Texture2D* getTexture(RenderGraphResourceHandle handle) const;
    // 建图时即可查询，包括尚未从池分配的纹理。
    std::optional<realtimerenderingengine::TextureDesc> textureDescription(RenderGraphResourceHandle handle) const;

    // 候选从低到高排列。每次执行结束时发布优先级最高且整张已写出的纹理。
    RenderGraphExportHandle exportTexture(const char* name, std::vector<RenderGraphResourceHandle> candidates);
    const realtimerenderingengine::Texture2D* exportedTexture(RenderGraphExportHandle handle) const;
    // 所选资源的帧图名称，视图借用至图重置或销毁。
    std::string_view exportedTextureName(RenderGraphExportHandle handle) const;

    // 两步登记允许消费者先占据自己的顺序位置，获得生产者句柄后再填写访问和回调。
    RenderGraphPassHandle reservePass();
    template<typename Execute>
    bool definePass(RenderGraphPassHandle slot, const char* name, std::vector<RenderGraphResourceAccess> resources,
        Execute&& execute, RenderGraphPassPurpose purpose = RenderGraphPassPurpose::TextureOutput) {
        if (slot.frame != frame_ || slot.index >= passes_.size() || passes_[slot.index]) return false;
        inheritTransientAttachmentActions(resources);
        recordBufferBoundaries(resources);
        passes_[slot.index] = std::make_unique<RenderGraphExecutePass<std::decay_t<Execute>>>(
            name, std::move(resources), std::forward<Execute>(execute), purpose);
        return true;
    }

    template<typename Execute>
    RenderGraphPassHandle addPass(const char* name, std::vector<RenderGraphResourceAccess> resources, Execute&& execute,
        RenderGraphPassPurpose purpose = RenderGraphPassPurpose::TextureOutput) {
        inheritTransientAttachmentActions(resources);
        recordBufferBoundaries(resources);
        passes_.push_back(std::make_unique<RenderGraphExecutePass<std::decay_t<Execute>>>(
            name, std::move(resources), std::forward<Execute>(execute), purpose));
        return {passes_.size() - 1, frame_};
    }

private:
    RenderGraphResourceHandle findOrImportTexture(const char* name, const realtimerenderingengine::Texture2D& texture);
    bool validate() const;
    bool compileOrder(std::vector<std::size_t>& order, realtimerenderingengine::GraphSnapshot* snapshot = nullptr) const;
    bool validateBufferReadbackOrder(const std::vector<std::size_t>& order) const;
    bool executePasses(realtimerenderingengine::RenderContext* context, bool outputsOnly,
        const std::vector<PassGpuTiming>& timings = {}, realtimerenderingengine::GraphProfiler* profiler = nullptr);
    void cullUnusedPasses(std::vector<std::size_t>& order) const;
    struct LeaseChanges {
        std::vector<std::size_t> acquire;
        std::vector<std::size_t> release;
    };
    std::vector<LeaseChanges> framebufferLifetimes(const std::vector<std::size_t>& order) const;
    void executePass(std::size_t passIndex, realtimerenderingengine::RenderContext* context,
        std::vector<const RenderGraphResourceAccess*>& ready, RenderGraphPassInputs& inputs,
        const std::vector<PassGpuTiming>& timings, realtimerenderingengine::GraphProfiler* profiler);
    bool declaresProducer(const RenderGraphResourceAccess& read, std::size_t consumer) const;
    struct AttachmentActions {
        realtimerenderingengine::AttachmentAction load;
        realtimerenderingengine::AttachmentStoreAction store;
    };
    std::optional<AttachmentActions> transientAttachmentActions(const RenderGraphResourceAccess& use) const;
    void inheritTransientAttachmentActions(std::vector<RenderGraphResourceAccess>& resources) const;
    void recordBufferBoundaries(const std::vector<RenderGraphResourceAccess>& resources);
    void acquireFramebuffer(std::size_t index);
    void releaseFramebuffer(std::size_t index);
    void releaseTransientResources();
    bool isValidHandle(RenderGraphResourceHandle handle) const;

    std::vector<std::unique_ptr<RenderGraphPass>> passes_;
    std::vector<RenderGraphResource> resources_;
    struct TextureExport {
        std::string name;
        std::vector<RenderGraphResourceHandle> candidates;
        RenderGraphResourceHandle published;
    };
    std::vector<TextureExport> exports_;
    struct TransientFramebuffer {
        realtimerenderingengine::RenderTargetDesc desc;
        std::size_t firstResource; // 依次列出各颜色槽位，若有深度附件则置于末尾。
        realtimerenderingengine::RenderTarget* target = nullptr;
    };
    std::vector<TransientFramebuffer> transientFramebuffers_;
    realtimerenderingengine::RenderTargetPool* transientPool_;
    std::uint64_t frame_;
    Stats stats_;
};
