#pragma once

#include "RenderGraphPass.h"
#include <cstddef>
#include <memory>
#include <type_traits>
#include <vector>

namespace realtimerenderingengine {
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
    };

    explicit RenderGraph(realtimerenderingengine::RenderTargetPool* transientPool = nullptr);
    ~RenderGraph();
    RenderGraph(const RenderGraph&) = delete;
    RenderGraph& operator=(const RenderGraph&) = delete;

    // Validate all declarations before allocation or command recording, then execute in registration order.
    // False indicates an invalid graph. Pass-local results are reported separately in Stats.
    bool execute(realtimerenderingengine::RenderContext* context);
    bool wasWritten(RenderGraphResourceHandle handle,
        const realtimerenderingengine::TextureSubresourceRange& range = {}) const;
    const Stats& stats() const { return stats_; }
    void clear();

    // An initialized external import may be read before any write in this graph, e.g. frame history.
    // Reimporting a materialized transient view returns its existing handle and preserves transient readiness.
    RenderGraphResourceHandle importTexture(const char* name, const realtimerenderingengine::Texture2D& texture,
        bool initialized = false);
    // Repeated declarations union the supplied mip/layer ranges of the same external texture.
    RenderGraphResourceHandle importInitializedTexture(const char* name, const realtimerenderingengine::Texture2D& texture,
        const realtimerenderingengine::TextureSubresourceRange& range = {});
    // The handle describes color attachment zero. The whole target is borrowed from the pool.
    RenderGraphResourceHandle createTransientRenderTarget(const char* name, const RenderGraphTextureDesc& desc);
    // Each texture has independent contents. All views share a single pool lease for their framebuffer.
    RenderGraphFramebufferViews createTransientFramebuffer(const char* name,
        const realtimerenderingengine::RenderTargetDesc& desc);
    realtimerenderingengine::RenderTarget* getRenderTarget(RenderGraphResourceHandle handle);
    const realtimerenderingengine::Texture2D* getTexture(RenderGraphResourceHandle handle) const;

    template<typename Execute>
    void addPass(const char* name, std::vector<RenderGraphResourceAccess> resources, Execute&& execute) {
        passes_.push_back(std::make_unique<RenderGraphExecutePass<std::decay_t<Execute>>>(
            name, std::move(resources), std::forward<Execute>(execute)));
    }

private:
    RenderGraphResourceHandle findOrImportTexture(const char* name, const realtimerenderingengine::Texture2D& texture);
    bool validate() const;
    void allocateTransientResources();
    void releaseTransientResources();
    bool isValidHandle(RenderGraphResourceHandle handle) const;

    std::vector<std::unique_ptr<RenderGraphPass>> passes_;
    std::vector<RenderGraphResource> resources_;
    struct TransientFramebuffer {
        realtimerenderingengine::RenderTargetDesc desc;
        std::size_t firstResource; // Color slots in order, followed by depth if present.
        realtimerenderingengine::RenderTarget* target = nullptr;
    };
    std::vector<TransientFramebuffer> transientFramebuffers_;
    realtimerenderingengine::RenderTargetPool* transientPool_;
    std::uint64_t frame_;
    Stats stats_;
};
