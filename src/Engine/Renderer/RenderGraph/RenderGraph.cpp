#include "RenderGraph.h"
#include "GraphProfiler.h"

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

bool overlaps(BufferRange lhs, BufferRange rhs) {
    return lhs.offset < rhs.offset + rhs.byteSize && rhs.offset < lhs.offset + lhs.byteSize;
}

void recordBufferRange(RenderGraphResource::ImportedBuffer& buffer, BufferRange range) {
    for (const auto offset : {range.offset, range.offset + range.byteSize}) {
        auto& boundaries = buffer.boundaries;
        const auto position = std::lower_bound(boundaries.begin(), boundaries.end(), offset);
        if (position == boundaries.end() || *position != offset) boundaries.insert(position, offset);
    }
}

BufferRange bufferRangeAt(const RenderGraphResource::ImportedBuffer& buffer, std::size_t index) {
    return {buffer.boundaries[index], buffer.boundaries[index + 1] - buffer.boundaries[index]};
}

template<typename Visit>
bool visitBufferRanges(const RenderGraphResource::ImportedBuffer& buffer, BufferRange range, Visit visit) {
    if (!buffer.native->contains(range)) return false;
    const auto& boundaries = buffer.boundaries;
    auto index = static_cast<std::size_t>(std::upper_bound(boundaries.begin(), boundaries.end(), range.offset) - boundaries.begin() - 1);
    for (; boundaries[index] < range.offset + range.byteSize; ++index) {
        if (!visit(index)) return false;
    }
    return true;
}

std::size_t resourcePartCount(const RenderGraphResource& resource) {
    if (resource.buffer) return resource.buffer->boundaries.size() - 1;
    return static_cast<std::size_t>(layerCount(resource.textureDesc)) * textureMipCount(resource.textureDesc);
}

template<typename Visit>
bool visitResourceParts(const RenderGraphResource& resource, const RenderGraphResourceAccess& use, Visit visit) {
    if (use.buffer) return resource.buffer && visitBufferRanges(*resource.buffer, use.buffer->range, visit);
    return !resource.buffer && visitSubresources(resource.textureDesc, use.range, visit);
}

bool supportsBufferAccess(const RenderGraphResource::ImportedBuffer& buffer, const RenderGraphResourceAccess& use) {
    return use.buffer &&
        (!use.optional || use.buffer->access == BufferAccess::FragmentStorageRead || use.buffer->access == BufferAccess::StorageRead) &&
        !use.storeAction && use.textureAccess == TextureAccess::Undefined &&
        use.access == RenderGraphResourceAccess::bufferAccessMode(use.buffer->access) &&
        validBufferTransition(*buffer.native, use.buffer->range, BufferAccess::Undefined, use.buffer->access);
}

bool supportsAccess(const TextureDesc& desc, const RenderGraphResourceAccess& use) {
    if (use.storeAction == AttachmentStoreAction::Discard && use.textureAccess != TextureAccess::ColorAttachment &&
        use.textureAccess != TextureAccess::DepthAttachment) return false;
    if (!textureSupportsAccess(desc, use.textureAccess)) return false;
    if (use.textureAccess == TextureAccess::DepthAttachment) return true; // 深度可仅测试或写入。
    if (use.textureAccess == TextureAccess::ColorAttachment) return use.access != RenderGraphAccess::Read;
    return use.access == RenderGraphResourceAccess::textureAccessMode(use.textureAccess) &&
        (!isStorageAccess(use.textureAccess) || !use.storeAction);
}
}

const Texture2D* RenderGraphPassInputs::sampledTexture(RenderGraphResourceHandle handle) const {
    for (const auto& sample : samples_) {
        if (sample.handle == handle) return sample.texture;
    }
    return nullptr;
}

const Texture2D* RenderGraphPassInputs::storageImage(RenderGraphResourceHandle handle, TextureSubresource subresource) const {
    for (const auto& image : images_) {
        const auto& range = image.range;
        if (image.handle == handle && subresource.mipLevel >= range.firstMip && subresource.mipLevel < range.firstMip + range.mipCount &&
            subresource.layer >= range.firstLayer && subresource.layer < range.firstLayer + range.layerCount) return image.texture;
    }
    return nullptr;
}

const Buffer* RenderGraphPassInputs::buffer(RenderGraphResourceHandle handle, BufferRange range) const {
    for (const auto& declared : buffers_) {
        if (declared.handle == handle && declared.buffer->contains(range) && range.offset >= declared.range.offset &&
            range.offset + range.byteSize <= declared.range.offset + declared.range.byteSize) return declared.buffer;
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

void RenderGraph::recordBufferBoundaries(const std::vector<RenderGraphResourceAccess>& resources) {
    for (const auto& use : resources) {
        if (!use.buffer || !isValidHandle(use.handle)) continue;
        auto& buffer = resources_[use.handle.index].buffer;
        if (buffer && buffer->native->contains(use.buffer->range)) recordBufferRange(*buffer, use.buffer->range);
    }
}

bool RenderGraph::declaresProducer(const RenderGraphResourceAccess& read, std::size_t consumer) const {
    const auto writer = *read.producer;
    if (writer.frame != frame_ || writer.index >= passes_.size() || writer.index == consumer ||
        read.access == RenderGraphAccess::Write) return false;
    const auto& resource = resources_[read.handle.index];
    std::vector<bool> written(resourcePartCount(resource));
    for (const auto& use : passes_[writer.index]->resources()) {
        if (use.handle != read.handle || use.access == RenderGraphAccess::Read ||
            use.storeAction == AttachmentStoreAction::Discard) continue;
        visitResourceParts(resource, use, [&](std::size_t index) { written[index] = true; return true; });
    }
    return visitResourceParts(resource, read, [&](std::size_t index) { return written[index]; });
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
            if (!isValidHandle(candidate) || resources_[candidate.index].buffer) {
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
            const bool valid = resource.buffer ? supportsBufferAccess(*resource.buffer, use) :
                (!use.buffer && resolveRange(resource.textureDesc, range) && supportsAccess(resource.textureDesc, use) &&
                    (!use.optional || use.textureAccess == TextureAccess::ShaderSample || use.textureAccess == TextureAccess::StorageRead));
            if (!valid) {
                Logger::Error("RenderGraph invalid resource range or access. pass=" + pass->name() +
                    ", resource=" + resource.name);
                return false;
            }
            const auto attachment = transientAttachmentActions(use);
            if (use.producer && !declaresProducer(use, passIndex)) {
                Logger::Error("RenderGraph invalid resource producer. pass=" + pass->name() + ", resource=" + resource.name);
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
                bool overlap = false;
                if (resource.buffer) {
                    overlap = overlaps(use.buffer->range, other.buffer->range);
                } else {
                    auto otherRange = other.range;
                    resolveRange(resource.textureDesc, otherRange);
                    overlap = overlaps(range, otherRange);
                }
                if (overlap) {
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

bool RenderGraph::compileOrder(std::vector<std::size_t>& order, GraphSnapshot* snapshot) const {
    bool hasForwardReference = false;
    for (std::size_t i = 0; i < passes_.size(); ++i)
        for (const auto& use : passes_[i]->resources())
            if (use.producer && use.producer->index > i) hasForwardReference = true;
    if (!hasForwardReference) {
        order.resize(passes_.size());
        std::iota(order.begin(), order.end(), std::size_t{0});
        // 无前向引用时无需排序。只在抓取时按登记顺序还原各子资源的读写和复用约束，
        // 不能为了查看依赖让普通图额外经过前向版本校验或改变执行顺序。
        if (snapshot) {
            struct Accesses {
                std::optional<std::size_t> writer;
                std::vector<std::size_t> readers;
            };
            std::vector<std::vector<Accesses>> history(resources_.size());
            for (const auto i : order) {
                auto& deps = snapshot->passes[i].dependencies;
                for (const auto& use : passes_[i]->resources()) {
                    auto& parts = history[use.handle.index];
                    const auto& resource = resources_[use.handle.index];
                    if (parts.empty()) parts.resize(resourcePartCount(resource));
                    visitResourceParts(resource, use, [&](std::size_t part) {
                        auto& h = parts[part];
                        if (h.writer && *h.writer != i) deps.push_back(*h.writer);
                        if (use.access == RenderGraphAccess::Read && use.storeAction != AttachmentStoreAction::Discard) {
                            h.readers.push_back(i);
                        } else {
                            for (const auto reader : h.readers) if (reader != i) deps.push_back(reader);
                            h.readers.clear();
                            h.writer = i;
                        }
                        return true;
                    });
                }
                std::sort(deps.begin(), deps.end());
                deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
            }
        }
        return true;
    }

    using UsesBySubresource = std::vector<std::vector<SubresourceUse>>;
    std::vector<UsesBySubresource> uses(resources_.size());
    for (std::size_t pass = 0; pass < passes_.size(); ++pass) {
        for (const auto& use : passes_[pass]->resources()) {
            auto& subresources = uses[use.handle.index];
            const auto& resource = resources_[use.handle.index];
            if (subresources.empty()) subresources.resize(resourcePartCount(resource));
            visitResourceParts(resource, use, [&](std::size_t index) {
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
    if (snapshot) {
        for (std::size_t from = 0; from < dependencies.outgoing.size(); ++from)
            for (const auto& edge : dependencies.outgoing[from]) snapshot->passes[edge.target].dependencies.push_back(from);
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
    if (!validate() || !compileOrder(order) || !validateBufferReadbackOrder(order)) return report;
    report.validOrder = true;
    std::vector<std::vector<bool>> possible;
    possible.reserve(resources_.size());
    for (const auto& resource : resources_) {
        auto& initialized = possible.emplace_back(resourcePartCount(resource));
        if (resource.buffer) {
            for (const auto& initial : resource.buffer->initialRanges) {
                if (!initial.initialized) continue;
                visitBufferRanges(*resource.buffer, initial.range, [&](std::size_t index) {
                    initialized[index] = true;
                    return true;
                });
            }
        } else {
            for (std::size_t i = 0; i < resource.initialContents.size(); ++i)
                initialized[i] = resource.initialContents[i].origin == Origin::Imported;
        }
    }
    std::vector<bool> canRun(passes_.size());
    for (const auto passIndex : order) {
        const auto& pass = *passes_[passIndex];
        const auto before = report.missing.size();
        for (const auto& use : pass.resources()) {
            if (use.optional || use.access == RenderGraphAccess::Write) continue;
            const auto& resource = resources_[use.handle.index];
            visitResourceParts(resource, use, [&](std::size_t index) {
                if (possible[use.handle.index][index] && (!use.producer || canRun[use.producer->index])) return true;
                if (resource.buffer) report.missing.push_back({pass.name(), resource.name, {}, bufferRangeAt(*resource.buffer, index)});
                else report.missing.push_back({pass.name(), resource.name, subresourceAt(resource.textureDesc, index)});
                return false;
            });
        }
        if (before != report.missing.size()) continue;
        canRun[passIndex] = true;
        for (const auto& use : pass.resources()) {
            // 阶段可以跳过，丢弃或写入均不会排除此前内容仍存在的可能。
            if (use.access == RenderGraphAccess::Read || use.storeAction == AttachmentStoreAction::Discard) continue;
            visitResourceParts(resources_[use.handle.index], use, [&](std::size_t index) {
                possible[use.handle.index][index] = true;
                return true;
            });
        }
    }
    return report;
}

bool RenderGraph::validateBufferReadbackOrder(const std::vector<std::size_t>& order) const {
    if (std::none_of(resources_.begin(), resources_.end(), [](const auto& resource) { return resource.buffer.has_value(); })) return true;
    std::vector<std::vector<bool>> readbackRanges(resources_.size());
    for (const auto passIndex : order) {
        const auto& pass = *passes_[passIndex];
        for (const auto& use : pass.resources()) {
            if (!use.buffer) continue;
            const auto& resource = resources_[use.handle.index];
            auto& prepared = readbackRanges[use.handle.index];
            if (use.buffer->access == BufferAccess::HostRead) {
                if (prepared.empty()) prepared.resize(resourcePartCount(resource));
                visitResourceParts(resource, use, [&](std::size_t index) { prepared[index] = true; return true; });
            } else if (use.access != RenderGraphAccess::Read && !prepared.empty()) {
                // CPU 只能在提交后看到本批次最终内容，其间不能覆盖已声明读回的字节。
                const bool unaffected = visitResourceParts(resource, use, [&](std::size_t index) { return !prepared[index]; });
                if (!unaffected) {
                    Logger::Error("RenderGraph buffer write follows HostRead. pass=" + pass.name() + ", resource=" + resource.name);
                    return false;
                }
            }
        }
    }
    return true;
}

bool RenderGraph::execute(RenderContext* context) {
    return executePasses(context, false);
}

bool RenderGraph::executeForOutputs(RenderContext* context, const std::vector<PassGpuTiming>& timings, GraphProfiler* profiler) {
    return executePasses(context, true, timings, profiler);
}

void RenderGraph::cullUnusedPasses(std::vector<std::size_t>& order) const {
    std::vector<std::size_t> position(passes_.size());
    for (std::size_t i = 0; i < order.size(); ++i) position[order[i]] = i;
    // 普通读取可回退到任何较早写入。指定版本的读取只受生产者及其后的覆盖影响。
    std::vector<std::vector<std::size_t>> neededFrom;
    neededFrom.reserve(resources_.size());
    for (const auto& resource : resources_)
        neededFrom.emplace_back(resourcePartCount(resource), order.size());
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
                return !visitResourceParts(resources_[index], use,
                    [&](std::size_t subresource) { return neededFrom[index][subresource] > i; });
            });
        if (!used) continue;
        keep[order[i]] = true;
        for (const auto& use : pass.resources()) {
            const auto index = use.handle.index;
            const auto& resource = resources_[index];
            if (use.access == RenderGraphAccess::Write) continue;
            const auto from = use.producer ? position[use.producer->index] : std::size_t{0};
            visitResourceParts(resource, use, [&](std::size_t subresource) {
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

namespace {
std::string versionList(const RenderGraphResource& resource, const RenderGraphResourceAccess& use) {
    std::string versions;
    visitResourceParts(resource, use, [&](std::size_t index) {
        const auto& content = resource.contents[index];
        if (!versions.empty()) versions += ", ";
        if (resource.buffer) {
            const auto part = bufferRangeAt(*resource.buffer, index);
            versions += std::to_string(part.offset) + "+" + std::to_string(part.byteSize);
        } else {
            const auto part = subresourceAt(resource.textureDesc, index);
            versions += "m" + std::to_string(part.mipLevel) + "/L" + std::to_string(part.layer);
        }
        versions += "=";
        if (content.origin == Origin::Pass) versions += "P" + std::to_string(content.writer);
        else versions += content.origin == Origin::Imported ? "导入" : "未定义";
        return true;
    });
    return versions;
}

GraphUseInfo describeUse(const RenderGraphResource& resource, const RenderGraphResourceAccess& use) {
    GraphUseInfo info{use.handle.index, use.access, use.optional};
    if (use.producer) info.producer = use.producer->index;
    if (use.buffer) {
        info.range = "B " + std::to_string(use.buffer->range.offset) + "+" + std::to_string(use.buffer->range.byteSize);
    } else {
        auto range = use.range;
        resolveRange(resource.textureDesc, range);
        info.range = "m" + std::to_string(range.firstMip) + "+" + std::to_string(range.mipCount) +
            " L" + std::to_string(range.firstLayer) + "+" + std::to_string(range.layerCount);
    }
    return info;
}
}

bool RenderGraph::executePasses(RenderContext* context, bool outputsOnly, const std::vector<PassGpuTiming>& timings, GraphProfiler* profiler) {
    for (auto& output : exports_) output.published = {};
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
    auto* inspection = profiler && profiler->inspection ? &*profiler->inspection : nullptr;
    auto* snapshot = inspection ? &inspection->snapshot : nullptr;
    if (snapshot) {
        *snapshot = {profiler->frame(), profiler->view()};
        inspection->copiedResource.reset();
        inspection->copiedPass.reset();
    }
    if (!validate()) {
        if (snapshot) snapshot->error = "图声明校验失败，详见日志";
        return false;
    }
    std::optional<std::size_t> preview;
    if (snapshot) {
        for (const auto& resource : resources_) {
            snapshot->resources.push_back({resource.name, bool(resource.transientFramebuffer), resource.textureDesc,
                resource.buffer ? resource.buffer->native->desc().byteSize : 0});
        }
        if (!inspection->attachment.empty() && inspection->copy) {
            const auto matches = [&](const auto& r) { return r.name == inspection->attachment; };
            if (std::count_if(resources_.begin(), resources_.end(), matches) == 1)
                preview = std::size_t(std::find_if(resources_.begin(), resources_.end(), matches) - resources_.begin());
        }
        for (const auto& pass : passes_) {
            auto& info = snapshot->passes.emplace_back();
            info.name = pass->name();
            info.result = "未调度";
            for (const auto& use : pass->resources()) info.uses.push_back(describeUse(resources_[use.handle.index], use));
        }
    }
    if (!compileOrder(order, snapshot)) {
        if (snapshot) snapshot->error = "版本冲突或依赖成环，详见日志";
        return false;
    }
    if (outputsOnly) cullUnusedPasses(order);
    if (!validateBufferReadbackOrder(order)) {
        if (snapshot) snapshot->error = "缓冲读回后存在覆盖";
        return false;
    }
    if (snapshot) {
        for (auto& info : snapshot->passes) info.result = "已裁剪：无导出或副作用依赖";
        for (std::size_t i = 0; i < order.size(); ++i) {
            auto& info = snapshot->passes[order[i]];
            info.order = i;
            for (const auto& use : info.uses) {
                auto& resource = snapshot->resources[use.resource];
                if (!resource.first) resource.first = i;
                resource.last = i;
            }
        }
    }
    std::vector<LeaseChanges> changes;
    if (outputsOnly) changes = framebufferLifetimes(order);
    else {
        for (std::size_t i = 0; i < transientFramebuffers_.size(); ++i) acquireFramebuffer(i);
    }
    stats_.culledPassCount = passes_.size() - order.size();
    for (auto& resource : resources_) {
        if (resource.initialContents.empty()) resource.contents.assign(resourcePartCount(resource), Contents{});
        else resource.contents = resource.initialContents;
        if (resource.buffer) {
            auto& buffer = *resource.buffer;
            buffer.accesses.assign(resourcePartCount(resource), BufferAccess::Undefined);
            for (const auto& initial : buffer.initialRanges) {
                visitBufferRanges(buffer, initial.range, [&](std::size_t index) {
                    buffer.accesses[index] = initial.previous;
                    if (initial.initialized) resource.contents[index] = {Origin::Imported};
                    return true;
                });
            }
        }
    }

    std::vector<const RenderGraphResourceAccess*> ready;
    RenderGraphPassInputs inputs;
    for (std::size_t i = 0; i < order.size(); ++i) {
        if (outputsOnly) for (const auto group : changes[i].acquire) acquireFramebuffer(group);
        const auto index = order[i];
        auto* info = snapshot ? &snapshot->passes[index] : nullptr;
        const auto& uses = passes_[index]->resources();
        if (info) {
            for (std::size_t j = 0; j < uses.size(); ++j)
                info->uses[j].before = versionList(resources_[uses[j].handle.index], uses[j]);
        }
        executePass(index, context, ready, inputs, timings, profiler);
        if (info) {
            for (std::size_t j = 0; j < uses.size(); ++j) {
                const auto& use = uses[j];
                const auto& r = resources_[use.handle.index];
                info->uses[j].after = versionList(r, use);
                // 只捕获这个阶段实际写成的基级附件。失败、丢弃和未定义输入不能借用池中的残留内容。
                if (preview != use.handle.index || !r.texture || r.contents.empty() ||
                    r.contents[0].origin != Origin::Pass || r.contents[0].writer != index ||
                    (use.textureAccess != TextureAccess::ColorAttachment && use.textureAccess != TextureAccess::DepthAttachment))
                    continue;
                inspection->copiedResource = *preview;
                inspection->copiedPass = index;
                inspection->copy(*r.texture);
            }
        }
        if (outputsOnly) for (const auto group : changes[i].release) releaseFramebuffer(group);
    }
    for (auto& output : exports_) {
        for (auto it = output.candidates.rbegin(); it != output.candidates.rend(); ++it) {
            if (wasWritten(*it)) {
                output.published = *it;
                break;
            }
        }
    }
    return true;
}

void RenderGraph::executePass(std::size_t passIndex, RenderContext* context,
    std::vector<const RenderGraphResourceAccess*>& ready, RenderGraphPassInputs& inputs,
    const std::vector<PassGpuTiming>& timings, GraphProfiler* profiler) {
    const auto& pass = passes_[passIndex];
    auto* info = profiler && profiler->inspection ? &profiler->inspection->snapshot.passes[passIndex] : nullptr;
    // 记录本阶段的任何资源状态转换之前，先确认所需资源已就绪。
    ready.clear();
    ready.reserve(pass->resources().size());
    inputs.samples_.clear();
    inputs.images_.clear();
    inputs.buffers_.clear();
    bool requiredInputsReady = true;
    for (const auto& use : pass->resources()) {
        const auto& resource = resources_[use.handle.index];
        std::size_t missing = 0;
        const bool readable = use.access == RenderGraphAccess::Write || visitResourceParts(resource,
            use, [&](std::size_t index) {
                missing = index;
                const auto& content = resource.contents[index];
                if (use.producer) return content.origin == Origin::Pass && content.writer == use.producer->index;
                if (use.optional && !use.allowInitializedImport) return content.origin == Origin::Pass;
                return content.origin != Origin::Undefined;
            });
        if ((!resource.texture && !resource.buffer) || !readable) {
            if (use.optional) continue;
            std::string detail = ", reason=texture unavailable";
            if (resource.buffer) {
                const auto part = bufferRangeAt(*resource.buffer, missing);
                detail = ", byteOffset=" + std::to_string(part.offset) + ", byteSize=" + std::to_string(part.byteSize);
            } else if (resource.texture) {
                const auto part = subresourceAt(resource.textureDesc, missing);
                detail = ", mip=" + std::to_string(part.mipLevel) + ", layer=" + std::to_string(part.layer);
            }
            if (resource.texture || resource.buffer)
                detail += use.producer ? ", required producer=" + passes_[use.producer->index]->name() : ", reason=undefined contents";
            Logger::Warn("RenderGraph resource unavailable. pass=" + pass->name() + ", resource=" + resource.name + detail);
            if (info) info->result = "跳过：资源不可用 " + resource.name + detail;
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
        if (resource.buffer) {
            const auto& buffer = *resource.buffer;
            const auto& requested = *use->buffer;
            const auto transitioned = context && visitBufferRanges(buffer, requested.range, [&](std::size_t index) {
                return context->transitionBuffer(*buffer.native, bufferRangeAt(buffer, index), buffer.accesses[index], requested.access);
            });
            if (!transitioned) {
                if (context && use->optional) {
                    Logger::Warn("RenderGraph optional buffer transition failed. pass=" + pass->name() + ", resource=" + resource.name);
                    continue;
                }
                if (info) info->result = "失败：缓冲转换 " + resource.name;
                Logger::Error("RenderGraph buffer transition failed. pass=" + pass->name() + ", resource=" + resource.name);
                transitionsSucceeded = false;
                break;
            }
            if (info) info->uses[use - pass->resources().data()].bound = true;
            inputs.buffers_.push_back({use->handle, buffer.native, requested.range});
            continue;
        }
        if (!context || !context->transitionTexture(*resource.texture, use->textureAccess, use->range)) {
            if (context && use->optional) {
                Logger::Warn("RenderGraph optional texture transition failed. pass=" + pass->name() +
                    ", resource=" + resource.name);
                continue;
            }
            if (info) info->result = "失败：纹理转换 " + resource.name;
            Logger::Error("RenderGraph texture transition failed. pass=" + pass->name() +
                ", resource=" + resource.name);
            transitionsSucceeded = false;
            break;
        }
        if (info) info->uses[use - pass->resources().data()].bound = true;
        if (use->textureAccess == TextureAccess::ShaderSample) {
            inputs.samples_.push_back({use->handle, resource.texture});
        } else if (isStorageAccess(use->textureAccess)) {
            auto range = use->range;
            resolveRange(resource.textureDesc, range);
            inputs.images_.push_back({use->handle, resource.texture, range});
        }
    }
    if (!transitionsSucceeded) {
        ++stats_.failedPassCount;
        return;
    }
    const auto timing = std::find_if(timings.begin(), timings.end(), [&](const auto& entry) { return entry.pass == pass->name(); });
    const bool measured = timing != timings.end();
    FrameTimingScope section(profiler ? profiler->passTimer(passIndex, pass->name()) : nullptr, profiler ? profiler->frame() : 0);
    FrameTimingScope timer(measured ? timing->timer : nullptr, measured ? timing->tag : 0);
    const auto result = pass->execute(context, inputs);
    section.finish(result == RenderGraphPassResult::Success);
    timer.finish(measured && result == RenderGraphPassResult::Success && (!timing->keepSample || timing->keepSample()));
    if (info) {
        info->executed = true;
        info->result = result == RenderGraphPassResult::Success ? "成功" :
            result == RenderGraphPassResult::Failed ? "失败：阶段回调返回 Failed" : "跳过：阶段回调返回 Skipped";
    }
    if (result == RenderGraphPassResult::Skipped) {
        ++stats_.skippedPassCount;
        return;
    }
    if (result == RenderGraphPassResult::Failed) ++stats_.failedPassCount;
    for (const auto& use : pass->resources()) {
        const bool discard = use.storeAction == AttachmentStoreAction::Discard;
        const bool changesContents = use.access != RenderGraphAccess::Read || discard;
        auto& resource = resources_[use.handle.index];
        if (!changesContents && !resource.buffer) continue;
        if (use.buffer && use.optional && !inputs.buffer(use.handle, use.buffer->range)) continue;
        visitResourceParts(resource, use, [&](std::size_t index) {
            if (resource.buffer) resource.buffer->accesses[index] = use.buffer->access;
            if (changesContents) {
                resource.contents[index] = result == RenderGraphPassResult::Success && !discard
                    ? Contents{Origin::Pass, passIndex} : Contents{};
            }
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
    return handle.frame == frame_ && handle.index < exports_.size() ? getTexture(exports_[handle.index].published) : nullptr;
}

std::string_view RenderGraph::exportedTextureName(RenderGraphExportHandle handle) const {
    if (handle.frame != frame_ || handle.index >= exports_.size()) return {};
    const auto selected = exports_[handle.index].published;
    return isValidHandle(selected) ? std::string_view(resources_[selected.index].name) : std::string_view{};
}

bool RenderGraph::wasWritten(RenderGraphResourceHandle handle, const TextureSubresourceRange& range) const {
    if (!isValidHandle(handle)) return false;
    const auto& resource = resources_[handle.index];
    return !resource.buffer && !resource.contents.empty() && visitSubresources(resource.textureDesc, range,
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

RenderGraphResourceHandle RenderGraph::importBuffer(const char* name, const Buffer& buffer) {
    if (!buffer.desc().byteSize || !validBufferUsage(buffer.desc().usage)) return {};
    for (std::size_t index = 0; index < resources_.size(); ++index) {
        const auto& existing = resources_[index].buffer;
        if (existing && existing->native == &buffer) return {static_cast<std::uint32_t>(index), frame_};
    }
    RenderGraphResource resource;
    resource.name = name ? name : "external buffer";
    resource.buffer.emplace();
    resource.buffer->native = &buffer;
    resource.buffer->boundaries = {0, buffer.desc().byteSize};
    resources_.push_back(std::move(resource));
    return {static_cast<std::uint32_t>(resources_.size() - 1), frame_};
}

RenderGraphResourceHandle RenderGraph::importBuffer(const char* name, const Buffer& buffer, BufferRange range,
    BufferAccess previous, bool initialized) {
    if (!buffer.contains(range) || (previous != BufferAccess::Undefined &&
        !validBufferTransition(buffer, range, BufferAccess::Undefined, previous))) return {};
    const auto handle = importBuffer(name, buffer);
    if (!handle.isValid()) return {};
    auto& data = *resources_[handle.index].buffer;
    for (const auto& initial : data.initialRanges) {
        if (initial.previous != previous && overlaps(initial.range, range)) {
            Logger::Error("RenderGraph conflicting initial buffer access. resource=" + resources_[handle.index].name);
            return {};
        }
    }
    recordBufferRange(data, range);
    data.initialRanges.push_back({range, previous, initialized});
    return handle;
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

std::optional<TextureDesc> RenderGraph::textureDescription(RenderGraphResourceHandle handle) const {
    if (!isValidHandle(handle) || resources_[handle.index].buffer) return std::nullopt;
    return resources_[handle.index].textureDesc;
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
