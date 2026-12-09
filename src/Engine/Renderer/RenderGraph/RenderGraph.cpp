#include "RenderGraph.h"
#include"RenderGraphPass.h"
#include <Renderer/RenderTargetPool.h>
#include <Base/Logger.h>

#include <algorithm>
#include <map>
#include <queue>
#include <set>
#include <sstream>

RenderGraph::RenderGraph(RenderTargetPool* transientPool)
    : transientPool_(transientPool) {

}

RenderGraph::~RenderGraph() {
	releaseTransientResources();
}

void RenderGraph::execute(RenderContext* renderContext) {
	compile();
	for (auto& resource : resources_) resource.written = false;
	for (const RenderGraphPass* pass : executionOrder_)
	{
		const_cast<RenderGraphPass*>(pass)->execute(renderContext);
	}
}

void RenderGraph::markWritten(RenderGraphResourceHandle handle) {
	if (isValidHandle(handle)) resources_[handle.index].written = true;
}

bool RenderGraph::wasWritten(RenderGraphResourceHandle handle) const {
	return isValidHandle(handle) && resources_[handle.index].written;
}

void RenderGraph::compile() {
	stats_ = {};
	stats_.passCount = passes.size();
	stats_.resourceCount = resources_.size();
	for (const RenderGraphResource& resource : resources_) {
		if (resource.kind == RenderGraphResourceKind::External) ++stats_.importedResourceCount;
		else ++stats_.transientResourceCount;
	}
	allocateTransientResources();
	executionOrder_.clear();
	if (passes.empty()) return;

	const size_t passCount = passes.size();
	std::vector<std::set<size_t>> edges(passCount);
	std::vector<size_t> indegree(passCount, 0);

	struct ResourceState {
		int lastWriter = -1;
		std::vector<size_t> readers;
	};
	std::map<std::string, ResourceState> resourceStates;

	auto addEdge = [&edges](size_t from, size_t to) {
		if (from != to) edges[from].insert(to);
	};

	for (size_t passIndex = 0; passIndex < passCount; ++passIndex) {
		for (const RenderGraphResourceAccess& resource : passes[passIndex]->resources()) {
			std::ostringstream key;
			if (resource.handle.isValid()) {
				if (!isValidHandle(resource.handle)) {
					Logger::Error("RenderGraph pass references an invalid resource handle. pass=" + passes[passIndex]->name());
					continue;
				}
				key << "handle:" << resource.handle.index;
				RenderGraphResource& graphResource = resources_[resource.handle.index];
				if (graphResource.firstUsePass < 0) graphResource.firstUsePass = static_cast<int>(passIndex);
				graphResource.lastUsePass = static_cast<int>(passIndex);
			}
			else {
				key << resource.name;
				if (resource.identity) key << '@' << resource.identity;
			}
			ResourceState& state = resourceStates[key.str()];

			const bool reads = resource.access == RenderGraphAccess::Read ||
				resource.access == RenderGraphAccess::ReadWrite;
			const bool writes = resource.access == RenderGraphAccess::Write ||
				resource.access == RenderGraphAccess::ReadWrite;
			if (reads && state.lastWriter >= 0) addEdge(static_cast<size_t>(state.lastWriter), passIndex);
			if (reads) state.readers.push_back(passIndex);
			if (writes) {
				if (state.lastWriter >= 0) addEdge(static_cast<size_t>(state.lastWriter), passIndex);
				for (size_t reader : state.readers) addEdge(reader, passIndex);
				state.readers.clear();
				state.lastWriter = static_cast<int>(passIndex);
			}
		}
	}

	for (size_t source = 0; source < passCount; ++source) {
		for (size_t destination : edges[source]) ++indegree[destination];
	}
	for (const auto& edgeList : edges) stats_.dependencyEdgeCount += edgeList.size();

	// 使用最小下标优先队列，保证没有依赖的 pass 保持提交顺序。
	std::priority_queue<size_t, std::vector<size_t>, std::greater<size_t>> ready;
	for (size_t index = 0; index < passCount; ++index) if (indegree[index] == 0) ready.push(index);
	while (!ready.empty()) {
		const size_t current = ready.top();
		ready.pop();
		executionOrder_.push_back(passes[current].get());
		for (size_t destination : edges[current]) {
			if (--indegree[destination] == 0) ready.push(destination);
		}
	}

	if (executionOrder_.size() != passCount) {
		++stats_.cycleCount;
		Logger::Error("RenderGraph dependency cycle detected; falling back to submission order.");
		executionOrder_.clear();
		for (const auto& pass : passes) executionOrder_.push_back(pass.get());
	}
	for (size_t index = 0; index < passCount; ++index) {
		if (executionOrder_[index] != passes[index].get()) ++stats_.reorderedPassCount;
	}
}

void RenderGraph::clear() {
	releaseTransientResources();
	passes.clear();
	executionOrder_.clear();
	resources_.clear();
	stats_ = {};
}

RenderGraphResourceHandle RenderGraph::importExternal(const char* name, const void* identity) {
	// 同一个长期 FBO/纹理在多个子系统之间传递时必须折叠成同一图资源；否则虽然
	// 名称相同，依赖分析仍会把它们误判为两个无关对象。
	if (identity) {
		for (size_t index = 0; index < resources_.size(); ++index) {
			const RenderGraphResource& existing = resources_[index];
			if (existing.kind == RenderGraphResourceKind::External && existing.externalIdentity == identity) {
				return { static_cast<uint32_t>(index) };
			}
		}
	}
	RenderGraphResource resource;
	resource.name = name ? name : "external";
	resource.kind = RenderGraphResourceKind::External;
	resource.externalIdentity = identity;
	resources_.emplace_back(std::move(resource));
	return { static_cast<uint32_t>(resources_.size() - 1) };
}

RenderGraphResourceHandle RenderGraph::importRenderTarget(const char* name, realtimerenderingengine::RenderTarget& target) {
	RenderGraphResourceHandle handle = importExternal(name, &target);
	resources_[handle.index].target = &target;
	return handle;
}

RenderGraphResourceHandle RenderGraph::createTransientRenderTarget(const char* name, const RenderGraphTextureDesc& desc) {
	RenderGraphResource resource;
	resource.name = name ? name : "transient";
	resource.kind = RenderGraphResourceKind::Transient;
	resource.desc = desc;
	resources_.emplace_back(std::move(resource));
	return { static_cast<uint32_t>(resources_.size() - 1) };
}

realtimerenderingengine::RenderTarget* RenderGraph::getRenderTarget(RenderGraphResourceHandle handle) {
	return isValidHandle(handle) ? resources_[handle.index].target : nullptr;
}

const realtimerenderingengine::RenderTarget* RenderGraph::getRenderTarget(RenderGraphResourceHandle handle) const {
	return isValidHandle(handle) ? resources_[handle.index].target : nullptr;
}

bool RenderGraph::isValidHandle(RenderGraphResourceHandle handle) const {
	return handle.isValid() && handle.index < resources_.size();
}

void RenderGraph::allocateTransientResources() {
	if (!transientPool_) return;
	for (RenderGraphResource& resource : resources_) {
		if (resource.kind == RenderGraphResourceKind::Transient && !resource.target) {
			resource.target = transientPool_->acquire(resource.desc.target);
			if (resource.target) ++stats_.transientAllocationCount;
		}
	}
}

void RenderGraph::releaseTransientResources() {
	if (!transientPool_) return;
	for (RenderGraphResource& resource : resources_) {
		if (resource.kind == RenderGraphResourceKind::Transient && resource.target) {
			transientPool_->release(resource.target);
			resource.target = nullptr;
		}
	}
}





