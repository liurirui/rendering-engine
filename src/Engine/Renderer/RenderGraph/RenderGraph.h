#pragma once

#ifndef RenderGraph_h
#define RenderGraph_h

#include <memory>
#include <vector>
#include <cstddef>
#include <initializer_list>
#include"RenderGraphPass.h"

namespace realtimerenderingengine {
    class RenderContext;
    class RenderTargetPool;
};

using namespace realtimerenderingengine;

class RenderGraph
{
public:

    struct Stats {
        size_t passCount = 0;
        size_t dependencyEdgeCount = 0;
        size_t reorderedPassCount = 0;
        size_t cycleCount = 0;
        size_t resourceCount = 0;
        size_t importedResourceCount = 0;
        size_t transientResourceCount = 0;
        size_t transientAllocationCount = 0;
    };

    explicit RenderGraph(RenderTargetPool* transientPool = nullptr);
    virtual ~RenderGraph();

    std::vector<std::unique_ptr<RenderGraphPass>> passes;

    void execute(RenderContext* renderContext);
    void markWritten(RenderGraphResourceHandle handle);
    bool wasWritten(RenderGraphResourceHandle handle) const;
    void compile();
    const Stats& stats() const { return stats_; }
    void clear();

    // 外部资源只登记身份，不转移所有权；可用于已有的 shadow FBO、场景目标或 swapchain。
    RenderGraphResourceHandle importExternal(const char* name, const void* identity);
    RenderGraphResourceHandle importRenderTarget(const char* name, realtimerenderingengine::RenderTarget& target);
    RenderGraphResourceHandle importTexture(const char* name, const realtimerenderingengine::Texture2D& texture);
    // 临时目标在 compile 前按描述从 Pool 获取，clear/destructor 时归还。
    RenderGraphResourceHandle createTransientRenderTarget(const char* name, const RenderGraphTextureDesc& desc);
    realtimerenderingengine::RenderTarget* getRenderTarget(RenderGraphResourceHandle handle);
    const realtimerenderingengine::RenderTarget* getRenderTarget(RenderGraphResourceHandle handle) const;
    const realtimerenderingengine::Texture2D* getTexture(RenderGraphResourceHandle handle) const;
    const std::vector<RenderGraphResource>& resources() const { return resources_; }

    template<typename ParameterStructType, typename ExecuteLambdaFunction>
    bool addPass(const char * passName, ParameterStructType * parameterStruct, ExecuteLambdaFunction && executeLambdaFunction);

    template<typename ParameterStructType, typename ExecuteLambdaFunction>
    bool addPass(const char* passName, ParameterStructType* parameterStruct,
        std::initializer_list<RenderGraphResourceAccess> resources,
        ExecuteLambdaFunction&& executeLambdaFunction);

    template<typename ParameterStructType, typename ExecuteLambdaFunction>
    bool addPass(const char* passName, ParameterStructType* parameterStruct,
        std::vector<RenderGraphResourceAccess> resources,
        ExecuteLambdaFunction&& executeLambdaFunction);

private:
    void allocateTransientResources();
    void releaseTransientResources();
    bool isValidHandle(RenderGraphResourceHandle handle) const;

    std::vector<RenderGraphPass*> executionOrder_;
    std::vector<RenderGraphResource> resources_;
    RenderTargetPool* transientPool_ = nullptr;
    Stats stats_;

};


#include "RenderGraph.inl"

#endif // !RenderGraph_h
