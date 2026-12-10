#include "RenderGraph.h"

#include <Base/Logger.h>
#include <Renderer/RenderTargetPool.h>
#include <atomic>

using namespace realtimerenderingengine;

namespace {
using Contents = RenderGraphResource::Contents;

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

bool RenderGraph::validate() const {
    for (const auto& pass : passes_) {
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
            // Texture bindings expose every mip and layer of the sampling view.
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

bool RenderGraph::execute(RenderContext* context) {
    stats_ = {};
    stats_.passCount = passes_.size();
    stats_.resourceCount = resources_.size();
    for (auto& resource : resources_) {
        resource.contents.clear();
        if (resource.kind == RenderGraphResourceKind::External) ++stats_.importedResourceCount;
        else ++stats_.transientResourceCount;
    }
    if (!validate()) return false;

    allocateTransientResources();
    for (auto& resource : resources_) {
        const auto& desc = resource.textureDesc;
        resource.contents.assign(static_cast<std::size_t>(layerCount(desc)) * textureMipCount(desc),
            resource.initialized ? Contents::Imported : Contents::Undefined);
    }

    std::vector<const RenderGraphResourceAccess*> ready;
    RenderGraphPassInputs inputs;
    for (const auto& pass : passes_) {
        // Check readiness before recording any transitions for this pass.
        ready.clear();
        ready.reserve(pass->resources().size());
        inputs.samples_.clear();
        bool requiredInputsReady = true;
        for (const auto& use : pass->resources()) {
            const auto& resource = resources_[use.handle.index];
            const bool readable = use.optional
                ? wasWritten(use.handle, use.range)
                : use.access == RenderGraphAccess::Write || visitSubresources(resource.textureDesc, use.range,
                    [&](std::size_t index) { return resource.contents[index] != Contents::Undefined; });
            if (!resource.texture || !readable) {
                if (use.optional) continue;
                Logger::Warn("RenderGraph resource unavailable. pass=" + pass->name() + ", resource=" + resource.name);
                requiredInputsReady = false;
                break;
            }
            ready.push_back(&use);
        }
        if (!requiredInputsReady) {
            ++stats_.skippedPassCount;
            continue;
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
            continue;
        }
        const auto result = pass->execute(context, inputs);
        if (result == RenderGraphPassResult::Skipped) {
            ++stats_.skippedPassCount;
            continue;
        }
        if (result == RenderGraphPassResult::Failed) ++stats_.failedPassCount;
        for (const auto& use : pass->resources()) {
            if (use.access == RenderGraphAccess::Read) continue;
            auto& resource = resources_[use.handle.index];
            visitSubresources(resource.textureDesc, use.range, [&](std::size_t index) {
                resource.contents[index] = result == RenderGraphPassResult::Success ? Contents::Written : Contents::Undefined;
                return true;
            });
        }
    }
    return true;
}

bool RenderGraph::wasWritten(RenderGraphResourceHandle handle, const TextureSubresourceRange& range) const {
    if (!isValidHandle(handle)) return false;
    const auto& resource = resources_[handle.index];
    return !resource.contents.empty() && visitSubresources(resource.textureDesc, range,
        [&](std::size_t index) { return resource.contents[index] == Contents::Written; });
}

void RenderGraph::clear() {
    releaseTransientResources();
    passes_.clear();
    resources_.clear();
    frame_ = nextGraphFrame();
    stats_ = {};
}

RenderGraphResourceHandle RenderGraph::importTexture(const char* name, const Texture2D& texture, bool initialized) {
    for (std::size_t index = 0; index < resources_.size(); ++index) {
        auto& existing = resources_[index];
        if (existing.kind == RenderGraphResourceKind::External && existing.texture == &texture) {
            existing.initialized = existing.initialized || initialized;
            return {static_cast<std::uint32_t>(index), frame_};
        }
    }
    RenderGraphResource resource;
    resource.name = name ? name : "external";
    resource.texture = &texture;
    resource.textureDesc = texture.desc();
    resource.initialized = initialized;
    resources_.push_back(std::move(resource));
    return {static_cast<std::uint32_t>(resources_.size() - 1), frame_};
}

RenderGraphResourceHandle RenderGraph::createTransientRenderTarget(const char* name, const RenderGraphTextureDesc& desc) {
    if (desc.target.colors.empty()) {
        Logger::Error("RenderGraph transient target requires color attachment zero.");
        return {};
    }
    RenderGraphResource resource;
    resource.name = name ? name : "transient";
    resource.kind = RenderGraphResourceKind::Transient;
    resource.desc = desc;
    resource.textureDesc = describeRenderTargetColor(desc.target.colors.front(), desc.target.width,
        desc.target.height, desc.target.samples);
    resources_.push_back(std::move(resource));
    return {static_cast<std::uint32_t>(resources_.size() - 1), frame_};
}

RenderTarget* RenderGraph::getRenderTarget(RenderGraphResourceHandle handle) {
    return isValidHandle(handle) ? resources_[handle.index].target : nullptr;
}

const Texture2D* RenderGraph::getTexture(RenderGraphResourceHandle handle) const {
    return isValidHandle(handle) ? resources_[handle.index].texture : nullptr;
}

bool RenderGraph::isValidHandle(RenderGraphResourceHandle handle) const {
    return handle.isValid() && handle.frame == frame_ && handle.index < resources_.size();
}

void RenderGraph::allocateTransientResources() {
    if (!transientPool_) return;
    for (auto& resource : resources_) {
        if (resource.kind != RenderGraphResourceKind::Transient || resource.target) continue;
        resource.target = transientPool_->acquire(resource.desc.target);
        if (resource.target) {
            resource.texture = resource.target->colorTexture();
            ++stats_.transientAllocationCount;
        }
    }
}

void RenderGraph::releaseTransientResources() {
    if (!transientPool_) return;
    for (auto& resource : resources_) {
        if (resource.kind == RenderGraphResourceKind::Transient && resource.target) {
            transientPool_->release(resource.target);
            resource.target = nullptr;
            resource.texture = nullptr;
        }
    }
}
