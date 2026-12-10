#pragma once

#include "RenderGraphResource.h"
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

enum class RenderGraphAccess {
    Read,
    Write,
    ReadWrite
};

enum class DepthAttachmentUse { TestOnly, Write };

struct RenderGraphResourceAccess {
    RenderGraphResourceHandle handle;
    RenderGraphAccess access;
    realtimerenderingengine::TextureAccess textureAccess;
    realtimerenderingengine::TextureSubresourceRange range;
    bool optional = false;

    static RenderGraphResourceAccess colorAttachment(RenderGraphResourceHandle handle,
        const realtimerenderingengine::ColorAttachment& color) {
        const auto access = color.action == realtimerenderingengine::AttachmentAction::Load
            ? RenderGraphAccess::ReadWrite : RenderGraphAccess::Write;
        return {handle, access, realtimerenderingengine::TextureAccess::ColorAttachment,
            {color.subresource.mipLevel, 1, color.subresource.layer, 1}};
    }

    static RenderGraphResourceAccess depthAttachment(RenderGraphResourceHandle handle,
        const realtimerenderingengine::DepthStencilAttachment& depth, DepthAttachmentUse use) {
        auto access = RenderGraphAccess::Write; // A clear writes even with depth writes disabled for draws.
        if (depth.action == realtimerenderingengine::AttachmentAction::Load)
            access = use == DepthAttachmentUse::TestOnly ? RenderGraphAccess::Read : RenderGraphAccess::ReadWrite;
        return {handle, access, realtimerenderingengine::TextureAccess::DepthAttachment,
            {depth.subresource.mipLevel, 1, depth.subresource.layer, 1}};
    }

    // Prepare this optional sample only after a pass has written the full view in this execution.
    static RenderGraphResourceAccess sampleIfWritten(RenderGraphResourceHandle handle) {
        RenderGraphResourceAccess use(handle, realtimerenderingengine::TextureAccess::ShaderSample);
        use.optional = true;
        return use;
    }

    RenderGraphResourceAccess(RenderGraphResourceHandle handle, realtimerenderingengine::TextureAccess usage,
        const realtimerenderingengine::TextureSubresourceRange& range = {})
        : RenderGraphResourceAccess(handle,
            usage == realtimerenderingengine::TextureAccess::ColorAttachment ||
            usage == realtimerenderingengine::TextureAccess::DepthAttachment ||
            usage == realtimerenderingengine::TextureAccess::ResolveDestination
                ? RenderGraphAccess::Write : RenderGraphAccess::Read, usage, range) {}

    RenderGraphResourceAccess(RenderGraphResourceHandle handle, RenderGraphAccess access,
        realtimerenderingengine::TextureAccess usage, const realtimerenderingengine::TextureSubresourceRange& range = {})
        : handle(handle), access(access), textureAccess(usage), range(range) {}
};

enum class RenderGraphPassResult {
    Success, // All declared writes finished successfully.
    Skipped, // No attachment contents were modified.
    Failed // Declared outputs may have been partially modified.
};

class RenderGraphPassInputs {
public:
    // Borrowed for this callback after the full sampling view has been prepared.
    const realtimerenderingengine::Texture2D* sampledTexture(RenderGraphResourceHandle handle) const;

private:
    friend class RenderGraph;
    struct Sample {
        RenderGraphResourceHandle handle;
        const realtimerenderingengine::Texture2D* texture;
    };
    std::vector<Sample> samples_;
};

class RenderGraphPass {
public:
    RenderGraphPass(const char* name, std::vector<RenderGraphResourceAccess> resources)
        : name_(name ? name : "unnamed"), resources_(std::move(resources)) {}
    virtual ~RenderGraphPass() = default;
    virtual RenderGraphPassResult execute(realtimerenderingengine::RenderContext* context,
        const RenderGraphPassInputs& inputs) = 0;
    const std::string& name() const { return name_; }
    const std::vector<RenderGraphResourceAccess>& resources() const { return resources_; }

private:
    std::string name_;
    std::vector<RenderGraphResourceAccess> resources_;
};

template<typename Execute>
class RenderGraphExecutePass final : public RenderGraphPass {
public:
    RenderGraphExecutePass(const char* name, std::vector<RenderGraphResourceAccess> resources, Execute execute)
        : RenderGraphPass(name, std::move(resources)), execute_(std::move(execute)) {}

    RenderGraphPassResult execute(realtimerenderingengine::RenderContext* context,
        const RenderGraphPassInputs& inputs) override {
        if constexpr (std::is_invocable_v<Execute&, realtimerenderingengine::RenderContext*, const RenderGraphPassInputs&>) {
            return execute_(context, inputs);
        } else {
            return execute_(context);
        }
    }

private:
    Execute execute_;
};
