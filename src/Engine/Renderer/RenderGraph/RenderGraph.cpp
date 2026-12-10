#include "RenderGraph.h"

#include <Base/Logger.h>
#include <Renderer/RenderTargetPool.h>
#include <algorithm>
#include <atomic>
#include <numeric>
#include <queue>

using namespace realtimerenderingengine;

namespace {
using Contents = RenderGraphResource::Contents;
using Origin = Contents::Origin;

std::uint64_t nextGraphFrame() {
    static std::atomic<std::uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

std::uint32_t layerCount(const TextureDesc& desc) {
    return desc.kind == TextureKind::Cube ? 6u : 1u;
}

bool resolveRange(const TextureDesc& desc, TextureSubresourceRange& range) {
    const auto mips = textureMipCount(desc);
    const auto layers = layerCount(desc);
    if (range.firstMip >= mips || range.firstLayer >= layers) return false;
    if (!range.mipCount) range.mipCount = mips - range.firstMip;
    if (!range.layerCount) range.layerCount = layers - range.firstLayer;
    return range.mipCount <= mips - range.firstMip && range.layerCount <= layers - range.firstLayer;
}

TextureSubresource subresourceAt(const TextureDesc& desc, std::size_t index) {
    const auto mips = textureMipCount(desc);
    return {static_cast<std::uint32_t>(index % mips), static_cast<std::uint32_t>(index / mips)};
}

template<typename Visit>
bool visitSubresources(const TextureDesc& desc, TextureSubresourceRange range, Visit visit) {
    if (!resolveRange(desc, range)) return false;
    const auto mips = textureMipCount(desc);
    for (auto layer = range.firstLayer; layer < range.firstLayer + range.layerCount; ++layer) {
        for (auto mip = range.firstMip; mip < range.firstMip + range.mipCount; ++mip) {
            if (!visit(static_cast<std::size_t>(layer) * mips + mip)) return false;
        }
    }
    return true;
}

bool overlaps(const TextureSubresourceRange& lhs, const TextureSubresourceRange& rhs) {
    return lhs.firstMip < rhs.firstMip + rhs.mipCount &&
        rhs.firstMip < lhs.firstMip + lhs.mipCount &&
        lhs.firstLayer < rhs.firstLayer + rhs.layerCount &&
        rhs.firstLayer < lhs.firstLayer + lhs.layerCount;
}

bool supportsAccess(const TextureDesc& desc, const RenderGraphResourceAccess& use) {
    if (use.storeAction == AttachmentStoreAction::Discard && use.textureAccess != TextureAccess::ColorAttachment &&
        use.textureAccess != TextureAccess::DepthAttachment) return false;
    switch (use.textureAccess) {
    case TextureAccess::ShaderSample:
        return use.access == RenderGraphAccess::Read && hasUsage(desc.usage, TextureUsage::Sampled);
    case TextureAccess::ColorAttachment:
        return use.access != RenderGraphAccess::Read && hasUsage(desc.usage, TextureUsage::ColorAttachment);
    case TextureAccess::DepthAttachment:
        return hasUsage(desc.usage, TextureUsage::DepthStencilAttachment);
    case TextureAccess::ResolveSource:
        return use.access == RenderGraphAccess::Read && hasUsage(desc.usage, TextureUsage::ResolveSource);
    case TextureAccess::ResolveDestination:
        return use.access == RenderGraphAccess::Write && hasUsage(desc.usage, TextureUsage::ResolveDestination);
    default:
        return false;
    }
}
}

const Texture2D* RenderGraphPassInputs::sampledTexture(RenderGraphResourceHandle handle) const {
    for (const auto& sample : samples_) {
        if (sample.handle == handle) return sample.texture;
    }
    return nullptr;
}

RenderGraph::RenderGraph(RenderTargetPool* transientPool)
    : transientPool_(transientPool), frame_(nextGraphFrame()) {}

RenderGraph::~RenderGraph() {
    releaseTransientResources();
}

std::optional<RenderGraph::AttachmentActions> RenderGraph::transientAttachmentActions(const RenderGraphResourceAccess& use) const {
    if (!isValidHandle(use.handle)) return std::nullopt;
    const auto& resource = resources_[use.handle.index];
    if (!resource.transientFramebuffer) return std::nullopt;
    const auto& framebuffer = transientFramebuffers_[*resource.transientFramebuffer];
    const auto slot = use.handle.index - framebuffer.firstResource;
    if (use.textureAccess == TextureAccess::ColorAttachment && slot < framebuffer.desc.colors.size()) {
        const auto& color = framebuffer.desc.colors[slot];
        return AttachmentActions{color.loadAction, color.storeAction};
    }
    if (use.textureAccess == TextureAccess::DepthAttachment && slot == framebuffer.desc.colors.size()) {
        const auto& depth = framebuffer.desc.depth;
        return AttachmentActions{depth.loadAction, depth.storeAction};
    }
    return std::nullopt;
}

void RenderGraph::inheritTransientAttachmentActions(std::vector<RenderGraphResourceAccess>& resources) const {
    for (auto& use : resources) {
        const auto attachment = transientAttachmentActions(use);
        if (!attachment) continue;
        if (!use.storeAction) use.storeAction = attachment->store;
        if (attachment->load == AttachmentAction::Load && use.access == RenderGraphAccess::Write)
            use.access = RenderGraphAccess::ReadWrite;
    }
}

bool RenderGraph::declaresProducer(const RenderGraphResourceAccess& read, std::size_t consumer) const {
    const auto writer = *read.producer;
    if (writer.frame != frame_ || writer.index >= passes_.size() || writer.index == consumer ||
        read.access == RenderGraphAccess::Write) return false;
    const auto& desc = resources_[read.handle.index].textureDesc;
    std::vector<bool> written(static_cast<std::size_t>(layerCount(desc)) * textureMipCount(desc));
    for (const auto& use : passes_[writer.index]->resources()) {
        if (use.handle != read.handle || use.access == RenderGraphAccess::Read ||
            use.storeAction == AttachmentStoreAction::Discard) continue;
        visitSubresources(desc, use.range, [&](std::size_t index) { written[index] = true; return true; });
    }
    return visitSubresources(desc, read.range, [&](std::size_t index) { return written[index]; });
}

bool RenderGraph::validate() const {
    for (const auto& pass : passes_) {
        if (!pass) {
            Logger::Error("RenderGraph reserved pass has no definition.");
            return false;
        }
    }
    for (const auto& output : exports_) {
        for (const auto candidate : output.candidates) {
            if (!isValidHandle(candidate)) {
                Logger::Error("RenderGraph invalid export candidate. output=" + output.name);
                return false;
            }
        }
    }
    for (std::size_t passIndex = 0; passIndex < passes_.size(); ++passIndex) {
        const auto& pass = passes_[passIndex];
        const auto& uses = pass->resources();
        for (std::size_t index = 0; index < uses.size(); ++index) {
            const auto& use = uses[index];
            if (!isValidHandle(use.handle)) {
                Logger::Error("RenderGraph invalid resource handle. pass=" + pass->name());
                return false;
            }
            const auto& resource = resources_[use.handle.index];
            auto range = use.range;
            if (!resolveRange(resource.textureDesc, range) || !supportsAccess(resource.textureDesc, use) ||
                (use.optional && use.textureAccess != TextureAccess::ShaderSample)) {
                Logger::Error("RenderGraph invalid texture range or access. pass=" + pass->name() +
                    ", resource=" + resource.name);
                return false;
            }
            const auto attachment = transientAttachmentActions(use);
            if (use.producer && !declaresProducer(use, passIndex)) {
                Logger::Error("RenderGraph invalid texture producer. pass=" + pass->name() + ", resource=" + resource.name);
                return false;
            }
            if (attachment && (use.storeAction != attachment->store ||
                (attachment->load == AttachmentAction::Clear && use.access == RenderGraphAccess::Read))) {
                Logger::Error("RenderGraph attachment access conflicts with framebuffer. pass=" + pass->name() +
                    ", resource=" + resource.name);
                return false;
            }
            // 纹理绑定会暴露采样视图中的所有 mip 层级和数组层。
            if (use.textureAccess == TextureAccess::ShaderSample &&
                (range.mipCount != textureMipCount(resource.textureDesc) ||
                    range.layerCount != layerCount(resource.textureDesc))) {
                Logger::Error("RenderGraph sampling requires the full texture view. pass=" + pass->name() +
                    ", resource=" + resource.name);
                return false;
            }
            for (std::size_t previous = 0; previous < index; ++previous) {
                const auto& other = uses[previous];
                if (other.handle != use.handle) continue;
                auto otherRange = other.range;
                resolveRange(resource.textureDesc, otherRange);
                if (overlaps(range, otherRange)) {
                    Logger::Error("RenderGraph overlapping declarations. pass=" + pass->name() +
                        ", resource=" + resource.name);
                    return false;
                }
            }
        }
    }
    return true;
}

namespace {
struct DependencyEdge {
    std::size_t target;
    std::size_t resource;
};

class PassDependencies {
public:
    explicit PassDependencies(std::size_t count) : outgoing(count), incoming(count) {}

    void add(std::size_t from, std::size_t to, std::size_t resource) {
        auto& edges = outgoing[from];
        if (std::any_of(edges.begin(), edges.end(), [to](const auto& edge) { return edge.target == to; })) return;
        edges.push_back({to, resource});
        ++incoming[to];
    }

    bool sort(std::vector<std::size_t>& order) {
        std::priority_queue<std::size_t, std::vector<std::size_t>, std::greater<>> ready;
        for (std::size_t i = 0; i < incoming.size(); ++i)
            if (!incoming[i]) ready.push(i);
        order.clear();
        while (!ready.empty()) {
            const auto pass = ready.top();
            ready.pop();
            order.push_back(pass);
            for (const auto& edge : outgoing[pass])
                if (--incoming[edge.target] == 0) ready.push(edge.target);
        }
        return order.size() == incoming.size();
    }

    std::vector<std::vector<DependencyEdge>> outgoing;
    std::vector<std::size_t> incoming;
};

struct SubresourceUse {
    std::size_t pass;
    const RenderGraphResourceAccess* access;
};

struct WriteChain {
    std::size_t first;
    std::size_t last;
    std::vector<std::size_t> members;
    std::vector<std::size_t> lastReaders;
};

struct SubresourceChains {
    std::size_t resource;
    std::vector<WriteChain> chains;
};

// 先登记版本本身要求的边，等所有资源都处理完，再决定独立写入链的物理覆盖顺序。
bool collectVersions(const std::vector<SubresourceUse>& uses, SubresourceChains& result,
    PassDependencies& graph, std::size_t& blockedPass) {
    struct Version {
        std::optional<std::size_t> overwrite;
        std::vector<std::size_t> readers;
        bool ordered = false;
    };
    std::vector<Version> versions(uses.size());
    std::vector<std::size_t> initialReaders, roots;
    std::optional<std::size_t> precedingWrite;
    std::optional<std::size_t> initialOverwrite;
    for (std::size_t i = 0; i < uses.size(); ++i) {
        const auto& access = *uses[i].access;
        auto source = precedingWrite;
        if (access.producer) {
            const auto found = std::lower_bound(uses.begin(), uses.end(), access.producer->index,
                [](const auto& use, std::size_t pass) { return use.pass < pass; });
            source = static_cast<std::size_t>(found - uses.begin());
        }
        // 只读后丢弃同样先消费旧内容，再终止这个版本。
        if (source && access.access != RenderGraphAccess::Write)
            graph.add(uses[*source].pass, uses[i].pass, result.resource);
        if (access.access == RenderGraphAccess::Read && access.storeAction != AttachmentStoreAction::Discard) {
            if (source) versions[*source].readers.push_back(uses[i].pass);
            else initialReaders.push_back(uses[i].pass);
        } else {
            if (source && access.access != RenderGraphAccess::Write) {
                auto& overwrite = versions[*source].overwrite;
                if (overwrite) {
                    blockedPass = uses[i].pass;
                    return false;
                }
                overwrite = i;
            } else {
                roots.push_back(i);
                if (access.access != RenderGraphAccess::Write) initialOverwrite = i;
            }
            precedingWrite = i;
        }
    }
    for (const auto root : roots) {
        auto& chain = result.chains.emplace_back(WriteChain{uses[root].pass, uses[root].pass, {}, {}});
        for (const auto reader : initialReaders) graph.add(reader, chain.first, result.resource);
        if (initialOverwrite && *initialOverwrite != root)
            graph.add(uses[*initialOverwrite].pass, chain.first, result.resource);
        for (std::optional<std::size_t> writer = root; writer; writer = versions[*writer].overwrite) {
            auto& version = versions[*writer];
            chain.last = uses[*writer].pass;
            chain.members.push_back(chain.last);
            chain.members.insert(chain.members.end(), version.readers.begin(), version.readers.end());
            if (version.overwrite) {
                for (const auto reader : version.readers)
                    graph.add(reader, uses[*version.overwrite].pass, result.resource);
            } else {
                chain.lastReaders = std::move(version.readers);
            }
            version.ordered = true;
        }
    }
    const auto cyclic = std::find_if(versions.begin(), versions.end(), [](const auto& v) { return v.overwrite && !v.ordered; });
    if (cyclic == versions.end()) return true;
    blockedPass = uses[static_cast<std::size_t>(cyclic - versions.begin())].pass;
    return false;
}

// 链成员间的传递依赖也约束链的先后，依赖路径允许经过其他纹理。
bool orderWriteChains(const SubresourceChains& data, PassDependencies& graph) {
    const auto& chains = data.chains;
    if (chains.size() < 2) return true;
    PassDependencies constraints(chains.size());
    std::vector<std::optional<std::size_t>> owner(graph.outgoing.size());
    for (std::size_t i = 0; i < chains.size(); ++i)
        for (const auto pass : chains[i].members) owner[pass] = i;
    for (std::size_t i = 0; i < chains.size(); ++i) {
        std::vector<bool> visited(owner.size());
        auto pending = chains[i].members;
        while (!pending.empty()) {
            const auto pass = pending.back();
            pending.pop_back();
            if (visited[pass]) continue;
            visited[pass] = true;
            if (owner[pass] && *owner[pass] != i) constraints.add(i, *owner[pass], data.resource);
            for (const auto& edge : graph.outgoing[pass]) pending.push_back(edge.target);
        }
    }
    std::vector<std::size_t> order;
    if (!constraints.sort(order)) return false;
    for (std::size_t i = 1; i < order.size(); ++i) {
        const auto& previous = chains[order[i - 1]];
        const auto next = chains[order[i]].first;
        graph.add(previous.last, next, data.resource);
        for (const auto reader : previous.lastReaders) graph.add(reader, next, data.resource);
    }
    return true;
}
}

bool RenderGraph::compileOrder(std::vector<std::size_t>& order) const {
    bool hasForwardReference = false;
    for (std::size_t i = 0; i < passes_.size(); ++i)
        for (const auto& use : passes_[i]->resources())
            if (use.producer && use.producer->index > i) hasForwardReference = true;
    if (!hasForwardReference) {
        order.resize(passes_.size());
        std::iota(order.begin(), order.end(), std::size_t{0});
        return true;
    }

    using UsesBySubresource = std::vector<std::vector<SubresourceUse>>;
    std::vector<UsesBySubresource> uses(resources_.size());
    for (std::size_t pass = 0; pass < passes_.size(); ++pass) {
        for (const auto& use : passes_[pass]->resources()) {
            auto& subresources = uses[use.handle.index];
            const auto& desc = resources_[use.handle.index].textureDesc;
            if (subresources.empty()) subresources.resize(static_cast<std::size_t>(layerCount(desc)) * textureMipCount(desc));
            visitSubresources(desc, use.range, [&](std::size_t index) {
                subresources[index].push_back({pass, &use});
                return true;
            });
        }
    }

    PassDependencies dependencies(passes_.size());
    std::vector<SubresourceChains> sharedStorage;
    for (std::size_t resource = 0; resource < uses.size(); ++resource) {
        for (const auto& subresource : uses[resource]) {
            if (subresource.size() < 2) continue;
            SubresourceChains data{resource, {}};
            std::size_t blocked = 0;
            if (!collectVersions(subresource, data, dependencies, blocked)) {
                Logger::Error("RenderGraph incompatible in-place versions. blocked pass=" + passes_[blocked]->name() +
                    ", resource=" + resources_[resource].name);
                return false;
            }
            if (data.chains.size() > 1) sharedStorage.push_back(std::move(data));
        }
    }
    for (const auto& data : sharedStorage) {
        if (!orderWriteChains(data, dependencies)) {
            Logger::Error("RenderGraph incompatible write chains. pass=" + passes_[data.chains.front().first]->name() +
                ", resource=" + resources_[data.resource].name);
            return false;
        }
    }
    if (dependencies.sort(order)) return true;
    for (std::size_t from = 0; from < passes_.size(); ++from) {
        if (!dependencies.incoming[from]) continue;
        for (const auto& edge : dependencies.outgoing[from]) {
            if (dependencies.incoming[edge.target])
                Logger::Error("RenderGraph dependency cycle blocks " + passes_[from]->name() + " -> " +
                    passes_[edge.target]->name() + ", resource=" + resources_[edge.resource].name);
        }
    }
    return false;
}

RenderGraph::InputReport RenderGraph::inspectRequiredInputs() const {
    InputReport report;
    std::vector<std::size_t> order;
    if (!validate() || !compileOrder(order)) return report;
    report.validOrder = true;
    std::vector<std::vector<bool>> possible;
    possible.reserve(resources_.size());
    for (const auto& resource : resources_) {
        auto& initialized = possible.emplace_back(static_cast<std::size_t>(layerCount(resource.textureDesc)) *
            textureMipCount(resource.textureDesc));
        for (std::size_t i = 0; i < resource.initialContents.size(); ++i)
            initialized[i] = resource.initialContents[i].origin == Origin::Imported;
    }
    std::vector<bool> canRun(passes_.size());
    for (const auto passIndex : order) {
        const auto& pass = *passes_[passIndex];
        const auto before = report.missing.size();
        for (const auto& use : pass.resources()) {
            if (use.optional || use.access == RenderGraphAccess::Write) continue;
            const auto& resource = resources_[use.handle.index];
            visitSubresources(resource.textureDesc, use.range, [&](std::size_t index) {
                if (possible[use.handle.index][index] && (!use.producer || canRun[use.producer->index])) return true;
                report.missing.push_back({pass.name(), resource.name, subresourceAt(resource.textureDesc, index)});
                return false;
            });
        }
        if (before != report.missing.size()) continue;
        canRun[passIndex] = true;
        for (const auto& use : pass.resources()) {
            // 阶段可以跳过，丢弃或写入均不会排除此前内容仍存在的可能。
            if (use.access == RenderGraphAccess::Read || use.storeAction == AttachmentStoreAction::Discard) continue;
            visitSubresources(resources_[use.handle.index].textureDesc, use.range, [&](std::size_t index) {
                possible[use.handle.index][index] = true;
                return true;
            });
        }
    }
    return report;
}

bool RenderGraph::execute(RenderContext* context) {
    return executePasses(context, false);
}

bool RenderGraph::executeForOutputs(RenderContext* context) {
    return executePasses(context, true);
}

void RenderGraph::cullUnusedPasses(std::vector<std::size_t>& order) const {
    std::vector<std::size_t> position(passes_.size());
    for (std::size_t i = 0; i < order.size(); ++i) position[order[i]] = i;
    // 普通读取可回退到任何较早写入。指定版本的读取只受生产者及其后的覆盖影响。
    std::vector<std::vector<std::size_t>> neededFrom;
    neededFrom.reserve(resources_.size());
    for (const auto& resource : resources_)
        neededFrom.emplace_back(static_cast<std::size_t>(layerCount(resource.textureDesc)) * textureMipCount(resource.textureDesc),
            order.size());
    for (const auto& output : exports_) {
        for (const auto candidate : output.candidates)
            std::fill(neededFrom[candidate.index].begin(), neededFrom[candidate.index].end(), 0);
    }
    std::vector<bool> keep(passes_.size());
    for (std::size_t i = order.size(); i-- > 0;) {
        const auto& pass = *passes_[order[i]];
        const bool used = pass.hasSideEffect() || std::any_of(pass.resources().begin(), pass.resources().end(),
            [&](const RenderGraphResourceAccess& use) {
                if (use.access == RenderGraphAccess::Read && use.storeAction != AttachmentStoreAction::Discard) return false;
                const auto index = use.handle.index;
                return !visitSubresources(resources_[index].textureDesc, use.range,
                    [&](std::size_t subresource) { return neededFrom[index][subresource] > i; });
            });
        if (!used) continue;
        keep[order[i]] = true;
        for (const auto& use : pass.resources()) {
            const auto index = use.handle.index;
            const auto& resource = resources_[index];
            if (use.access == RenderGraphAccess::Write) continue;
            const auto from = use.producer ? position[use.producer->index] : std::size_t{0};
            visitSubresources(resource.textureDesc, use.range, [&](std::size_t subresource) {
                auto& start = neededFrom[index][subresource];
                start = (std::min)(start, from);
                return true;
            });
        }
    }
    order.erase(std::remove_if(order.begin(), order.end(), [&](auto pass) { return !keep[pass]; }), order.end());
}

std::vector<RenderGraph::LeaseChanges> RenderGraph::framebufferLifetimes(const std::vector<std::size_t>& order) const {
    struct Interval { std::size_t first, last; };
    std::vector<Interval> intervals(transientFramebuffers_.size(), {order.size(), 0});
    for (std::size_t i = 0; i < order.size(); ++i) {
        for (const auto& use : passes_[order[i]]->resources()) {
            const auto group = resources_[use.handle.index].transientFramebuffer;
            if (!group) continue;
            auto& interval = intervals[*group];
            interval.first = (std::min)(interval.first, i);
            interval.last = i;
        }
    }
    // 任一候选都有可能成为发布结果；同一 framebuffer 的其他槽位共用这份租约。
    for (const auto& output : exports_)
        for (const auto candidate : output.candidates)
            if (const auto group = resources_[candidate.index].transientFramebuffer) intervals[*group].last = order.size();
    std::vector<LeaseChanges> changes(order.size());
    for (std::size_t group = 0; group < intervals.size(); ++group) {
        const auto& interval = intervals[group];
        if (interval.first == order.size()) continue;
        changes[interval.first].acquire.push_back(group);
        if (interval.last < order.size()) changes[interval.last].release.push_back(group);
    }
    return changes;
}

bool RenderGraph::executePasses(RenderContext* context, bool outputsOnly) {
    for (auto& output : exports_) output.published = nullptr;
    if (outputsOnly) releaseTransientResources();
    stats_ = {};
    stats_.passCount = passes_.size();
    stats_.resourceCount = resources_.size();
    for (auto& resource : resources_) {
        resource.contents.clear();
        if (!resource.transientFramebuffer) ++stats_.importedResourceCount;
        else ++stats_.transientResourceCount;
    }
    std::vector<std::size_t> order;
    if (!validate() || !compileOrder(order)) return false;

    std::vector<LeaseChanges> changes;
    if (outputsOnly) {
        cullUnusedPasses(order);
        changes = framebufferLifetimes(order);
    } else {
        for (std::size_t i = 0; i < transientFramebuffers_.size(); ++i) acquireFramebuffer(i);
    }
    stats_.culledPassCount = passes_.size() - order.size();
    for (auto& resource : resources_) {
        const auto& desc = resource.textureDesc;
        if (resource.initialContents.empty())
            resource.contents.assign(static_cast<std::size_t>(layerCount(desc)) * textureMipCount(desc), Contents{});
        else
            resource.contents = resource.initialContents;
    }

    std::vector<const RenderGraphResourceAccess*> ready;
    RenderGraphPassInputs inputs;
    for (std::size_t i = 0; i < order.size(); ++i) {
        if (outputsOnly) for (const auto group : changes[i].acquire) acquireFramebuffer(group);
        executePass(order[i], context, ready, inputs);
        if (outputsOnly) for (const auto group : changes[i].release) releaseFramebuffer(group);
    }
    for (auto& output : exports_) {
        for (auto it = output.candidates.rbegin(); it != output.candidates.rend(); ++it) {
            if (wasWritten(*it)) {
                output.published = getTexture(*it);
                break;
            }
        }
    }
    return true;
}

void RenderGraph::executePass(std::size_t passIndex, RenderContext* context,
    std::vector<const RenderGraphResourceAccess*>& ready, RenderGraphPassInputs& inputs) {
    const auto& pass = passes_[passIndex];
    // 记录本阶段的任何资源状态转换之前，先确认所需资源已就绪。
    ready.clear();
    ready.reserve(pass->resources().size());
    inputs.samples_.clear();
    bool requiredInputsReady = true;
    for (const auto& use : pass->resources()) {
        const auto& resource = resources_[use.handle.index];
        std::size_t missing = 0;
        const bool readable = use.access == RenderGraphAccess::Write || visitSubresources(resource.textureDesc,
            use.range, [&](std::size_t index) {
                missing = index;
                const auto& content = resource.contents[index];
                if (use.producer) return content.origin == Origin::Pass && content.writer == use.producer->index;
                return use.optional ? content.origin == Origin::Pass : content.origin != Origin::Undefined;
            });
        if (!resource.texture || !readable) {
            if (use.optional) continue;
            std::string detail = ", reason=texture unavailable";
            if (resource.texture) {
                const auto part = subresourceAt(resource.textureDesc, missing);
                detail = ", mip=" + std::to_string(part.mipLevel) + ", layer=" + std::to_string(part.layer) +
                    (use.producer ? ", required producer=" + passes_[use.producer->index]->name() : ", reason=undefined contents");
            }
            Logger::Warn("RenderGraph resource unavailable. pass=" + pass->name() + ", resource=" + resource.name + detail);
            requiredInputsReady = false;
            break;
        }
        ready.push_back(&use);
    }
    if (!requiredInputsReady) {
        ++stats_.skippedPassCount;
        return;
    }
    bool transitionsSucceeded = true;
    for (const auto* use : ready) {
        const auto& resource = resources_[use->handle.index];
        if (!context || !context->transitionTexture(*resource.texture, use->textureAccess, use->range)) {
            if (context && use->optional) {
                Logger::Warn("RenderGraph optional sample transition failed. pass=" + pass->name() +
                    ", resource=" + resource.name);
                continue;
            }
            Logger::Error("RenderGraph texture transition failed. pass=" + pass->name() +
                ", resource=" + resource.name);
            transitionsSucceeded = false;
            break;
        }
        if (use->textureAccess == TextureAccess::ShaderSample) {
            inputs.samples_.push_back({use->handle, resource.texture});
        }
    }
    if (!transitionsSucceeded) {
        ++stats_.failedPassCount;
        return;
    }
    const auto result = pass->execute(context, inputs);
    if (result == RenderGraphPassResult::Skipped) {
        ++stats_.skippedPassCount;
        return;
    }
    if (result == RenderGraphPassResult::Failed) ++stats_.failedPassCount;
    for (const auto& use : pass->resources()) {
        const bool discard = use.storeAction == AttachmentStoreAction::Discard;
        if (use.access == RenderGraphAccess::Read && !discard) continue;
        auto& resource = resources_[use.handle.index];
        visitSubresources(resource.textureDesc, use.range, [&](std::size_t index) {
            resource.contents[index] = result == RenderGraphPassResult::Success && !discard
                ? Contents{Origin::Pass, passIndex} : Contents{};
            return true;
        });
    }
}

RenderGraphPassHandle RenderGraph::reservePass() {
    passes_.emplace_back();
    return {passes_.size() - 1, frame_};
}

RenderGraphExportHandle RenderGraph::exportTexture(const char* name, std::vector<RenderGraphResourceHandle> candidates) {
    if (candidates.empty()) return {};
    exports_.push_back({name ? name : "output", std::move(candidates)});
    return {exports_.size() - 1, frame_};
}

const Texture2D* RenderGraph::exportedTexture(RenderGraphExportHandle handle) const {
    return handle.frame == frame_ && handle.index < exports_.size() ? exports_[handle.index].published : nullptr;
}

bool RenderGraph::wasWritten(RenderGraphResourceHandle handle, const TextureSubresourceRange& range) const {
    if (!isValidHandle(handle)) return false;
    const auto& resource = resources_[handle.index];
    return !resource.contents.empty() && visitSubresources(resource.textureDesc, range,
        [&](std::size_t index) { return resource.contents[index].origin == Origin::Pass; });
}

void RenderGraph::clear() {
    exports_.clear();
    releaseTransientResources();
    passes_.clear();
    resources_.clear();
    transientFramebuffers_.clear();
    frame_ = nextGraphFrame();
    stats_ = {};
}

RenderGraphResourceHandle RenderGraph::importTexture(const char* name, const Texture2D& texture, bool initialized) {
    return initialized ? importInitializedTexture(name, texture) : findOrImportTexture(name, texture);
}

RenderGraphResourceHandle RenderGraph::importInitializedTexture(const char* name, const Texture2D& texture,
    const TextureSubresourceRange& range) {
    auto resolved = range;
    const auto& desc = texture.desc();
    if (!resolveRange(desc, resolved)) {
        Logger::Error("RenderGraph invalid initial content range. resource=" + std::string(name ? name : "external"));
        return {};
    }
    const auto handle = findOrImportTexture(name, texture);
    auto& resource = resources_[handle.index];
    if (resource.transientFramebuffer) return handle;
    if (resource.initialContents.empty())
        resource.initialContents.resize(static_cast<std::size_t>(layerCount(desc)) * textureMipCount(desc));
    visitSubresources(desc, resolved, [&](std::size_t index) {
        resource.initialContents[index] = {Origin::Imported};
        return true;
    });
    return handle;
}

RenderGraphResourceHandle RenderGraph::findOrImportTexture(const char* name, const Texture2D& texture) {
    for (std::size_t index = 0; index < resources_.size(); ++index) {
        const auto& existing = resources_[index];
        if (existing.texture == &texture) {
            return {static_cast<std::uint32_t>(index), frame_};
        }
    }
    RenderGraphResource resource;
    resource.name = name ? name : "external";
    resource.texture = &texture;
    resource.textureDesc = texture.desc();
    resources_.push_back(std::move(resource));
    return {static_cast<std::uint32_t>(resources_.size() - 1), frame_};
}

RenderGraphResourceHandle RenderGraph::createTransientRenderTarget(const char* name, const RenderGraphTextureDesc& desc) {
    if (desc.target.colors.empty()) {
        Logger::Error("RenderGraph transient target requires color attachment zero.");
        return {};
    }
    return createTransientFramebuffer(name, desc.target).colors.front();
}

RenderGraphFramebufferViews RenderGraph::createTransientFramebuffer(const char* name, const RenderTargetDesc& desc) {
    RenderGraphFramebufferViews views;
    if (desc.colors.empty() && !desc.depth.enabled) {
        Logger::Error("RenderGraph transient framebuffer requires at least one attachment.");
        return views;
    }
    const std::string label = name ? name : "transient";
    const auto first = resources_.size();
    const auto addView = [&](std::string viewName, TextureDesc textureDesc) {
        RenderGraphResource resource;
        resource.name = std::move(viewName);
        resource.transientFramebuffer = transientFramebuffers_.size();
        resource.textureDesc = std::move(textureDesc);
        resources_.push_back(std::move(resource));
        return RenderGraphResourceHandle{static_cast<std::uint32_t>(resources_.size() - 1), frame_};
    };
    try {
        views.colors.reserve(desc.colors.size());
        for (std::size_t slot = 0; slot < desc.colors.size(); ++slot) {
            views.colors.push_back(addView(slot == 0 ? label : label + ".color" + std::to_string(slot),
                describeRenderTargetColor(desc.colors[slot], desc.width, desc.height, desc.samples)));
        }
        if (desc.depth.enabled) {
            views.depth = addView(label + ".depth", describeRenderTargetDepth(desc.depth, desc.width, desc.height, desc.samples));
        }
        views.framebuffer = {transientFramebuffers_.size(), frame_};
        transientFramebuffers_.push_back({desc, first});
    } catch (...) {
        resources_.resize(first);
        throw;
    }
    return views;
}

RenderTarget* RenderGraph::framebufferTarget(RenderGraphFramebufferHandle handle) {
    if (handle.frame != frame_ || handle.index >= transientFramebuffers_.size()) return nullptr;
    return transientFramebuffers_[handle.index].target;
}

RenderTarget* RenderGraph::getRenderTarget(RenderGraphResourceHandle handle) {
    if (!isValidHandle(handle)) return nullptr;
    const auto index = resources_[handle.index].transientFramebuffer;
    return index ? framebufferTarget({*index, frame_}) : nullptr;
}

const Texture2D* RenderGraph::getTexture(RenderGraphResourceHandle handle) const {
    return isValidHandle(handle) ? resources_[handle.index].texture : nullptr;
}

bool RenderGraph::isValidHandle(RenderGraphResourceHandle handle) const {
    return handle.isValid() && handle.frame == frame_ && handle.index < resources_.size();
}

void RenderGraph::acquireFramebuffer(std::size_t index) {
    auto& framebuffer = transientFramebuffers_[index];
    if (!transientPool_ || framebuffer.target) return;
    framebuffer.target = transientPool_->acquire(framebuffer.desc);
    if (!framebuffer.target) return;
    ++stats_.transientAllocationCount;
    auto view = framebuffer.firstResource;
    for (std::size_t slot = 0; slot < framebuffer.desc.colors.size(); ++slot)
        resources_[view++].texture = framebuffer.target->colorTexture(slot);
    if (framebuffer.desc.depth.enabled) resources_[view].texture = framebuffer.target->depthTexture();
}

void RenderGraph::releaseFramebuffer(std::size_t index) {
    auto& framebuffer = transientFramebuffers_[index];
    if (!framebuffer.target) return;
    transientPool_->release(framebuffer.target);
    framebuffer.target = nullptr;
    const auto count = framebuffer.desc.colors.size() + (framebuffer.desc.depth.enabled ? 1 : 0);
    for (std::size_t slot = 0; slot < count; ++slot) resources_[framebuffer.firstResource + slot].texture = nullptr;
}

void RenderGraph::releaseTransientResources() {
    for (std::size_t i = 0; i < transientFramebuffers_.size(); ++i) releaseFramebuffer(i);
}
