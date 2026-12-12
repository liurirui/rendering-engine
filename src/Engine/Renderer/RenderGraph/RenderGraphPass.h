#pragma once

#include "RenderGraphResource.h"
#include <optional>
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
    struct BufferUse {
        realtimerenderingengine::BufferAccess access;
        realtimerenderingengine::BufferRange range;
    };

    RenderGraphResourceHandle handle;
    RenderGraphAccess access;
    realtimerenderingengine::TextureAccess textureAccess;
    realtimerenderingengine::TextureSubresourceRange range;
    bool optional = false;
    bool allowInitializedImport = false;
    // 省略时继承图自建附件的保存动作，外部附件默认保留。
    std::optional<realtimerenderingengine::AttachmentStoreAction> storeAction;
    // 指定后，读取范围内的每个子资源都须仍由这个 Pass 的成功写入提供。
    std::optional<RenderGraphPassHandle> producer;
    std::optional<BufferUse> buffer;

    static RenderGraphAccess bufferAccessMode(realtimerenderingengine::BufferAccess access) {
        if (access == realtimerenderingengine::BufferAccess::StorageWrite) return RenderGraphAccess::Write;
        if (access == realtimerenderingengine::BufferAccess::StorageReadWrite) return RenderGraphAccess::ReadWrite;
        return RenderGraphAccess::Read;
    }

    RenderGraphResourceAccess(RenderGraphResourceHandle handle, realtimerenderingengine::BufferAccess access,
        realtimerenderingengine::BufferRange range)
        : handle(handle), access(bufferAccessMode(access)), textureAccess(realtimerenderingengine::TextureAccess::Undefined),
          buffer(BufferUse{access, range}) {}

    static RenderGraphResourceAccess colorAttachment(RenderGraphResourceHandle handle,
        const realtimerenderingengine::ColorAttachment& color) {
        const auto access = color.action == realtimerenderingengine::AttachmentAction::Load
            ? RenderGraphAccess::ReadWrite : RenderGraphAccess::Write;
        return {handle, access, realtimerenderingengine::TextureAccess::ColorAttachment,
            {color.subresource.mipLevel, 1, color.subresource.layer, 1}, color.storeAction};
    }

    static RenderGraphResourceAccess depthAttachment(RenderGraphResourceHandle handle,
        const realtimerenderingengine::DepthStencilAttachment& depth, DepthAttachmentUse use) {
        auto access = RenderGraphAccess::Write; // 即使绘制时关闭深度写入，清除操作仍会写入深度。
        if (depth.action == realtimerenderingengine::AttachmentAction::Load)
            access = use == DepthAttachmentUse::TestOnly ? RenderGraphAccess::Read : RenderGraphAccess::ReadWrite;
        return {handle, access, realtimerenderingengine::TextureAccess::DepthAttachment,
            {depth.subresource.mipLevel, 1, depth.subresource.layer, 1}, depth.storeAction};
    }

    // 采样视图覆盖的每个 mip 和层都在本次执行中标记为 Written 后，才准备这项可选采样。
    static RenderGraphResourceAccess sampleIfWritten(RenderGraphResourceHandle handle) {
        RenderGraphResourceAccess use(handle, realtimerenderingengine::TextureAccess::ShaderSample);
        use.optional = true;
        return use;
    }

    // 也允许采样宿主声明内容已初始化的导入纹理。未定义内容或转换失败时仍可继续执行。
    static RenderGraphResourceAccess sampleIfAvailable(RenderGraphResourceHandle handle) {
        auto use = sampleIfWritten(handle);
        use.allowInitializedImport = true;
        return use;
    }

    // 只有整个缓冲区间由本帧写入或由明确允许的导入提供时，才借给片元阶段。
    static RenderGraphResourceAccess readFragmentStorageIfAvailable(RenderGraphResourceHandle handle,
        realtimerenderingengine::BufferRange range, bool allowInitializedImport = false) {
        RenderGraphResourceAccess use(handle, realtimerenderingengine::BufferAccess::FragmentStorageRead, range);
        use.optional = true;
        use.allowInitializedImport = allowInitializedImport;
        return use;
    }

    // 可选的图像生产阶段失败时，读者可以使用备用输入。
    static RenderGraphResourceAccess readStorageImageIfWritten(RenderGraphResourceHandle handle,
        realtimerenderingengine::TextureSubresourceRange range) {
        RenderGraphResourceAccess use(handle, realtimerenderingengine::TextureAccess::StorageRead, range);
        use.optional = true;
        return use;
    }

    // Compute 可在整段灯表写入后借用，也可在可选生产阶段失败时继续使用基础路径。
    static RenderGraphResourceAccess readComputeStorageIfAvailable(RenderGraphResourceHandle handle,
        realtimerenderingengine::BufferRange range, bool allowInitializedImport = false) {
        RenderGraphResourceAccess use(handle, realtimerenderingengine::BufferAccess::StorageRead, range);
        use.optional = true;
        use.allowInitializedImport = allowInitializedImport;
        return use;
    }

    RenderGraphResourceAccess(RenderGraphResourceHandle handle, realtimerenderingengine::TextureAccess usage,
        const realtimerenderingengine::TextureSubresourceRange& range = {})
        : RenderGraphResourceAccess(handle,
            textureAccessMode(usage), usage, range) {}

    RenderGraphResourceAccess(RenderGraphResourceHandle handle, RenderGraphAccess access,
        realtimerenderingengine::TextureAccess usage, const realtimerenderingengine::TextureSubresourceRange& range = {},
        std::optional<realtimerenderingengine::AttachmentStoreAction> store = std::nullopt)
        : handle(handle), access(access), textureAccess(usage), range(range), storeAction(store) {}

    static RenderGraphAccess textureAccessMode(realtimerenderingengine::TextureAccess usage) {
        using Access = realtimerenderingengine::TextureAccess;
        if (usage == Access::StorageReadWrite) return RenderGraphAccess::ReadWrite;
        if (usage == Access::ColorAttachment || usage == Access::DepthAttachment || usage == Access::ResolveDestination ||
            realtimerenderingengine::writesStorage(usage)) return RenderGraphAccess::Write;
        return RenderGraphAccess::Read;
    }
};

enum class RenderGraphPassResult {
    Success, // 已成功完成全部声明的写入。
    Skipped, // 所有附件均保留原有内容。
    Failed // 已声明的输出可能已被部分修改。
};

class RenderGraphPassInputs {
public:
    // 准备好整个采样视图后，仅在本次回调期间借用。
    const realtimerenderingengine::Texture2D* sampledTexture(RenderGraphResourceHandle handle) const;
    // 仅借用本阶段已按存储访问准备好的单个 mip/层视图。
    const realtimerenderingengine::Texture2D* storageImage(RenderGraphResourceHandle handle,
        realtimerenderingengine::TextureSubresource subresource = {}) const;
    // 仅在本次回调借用，且请求的字节范围必须包含于本阶段的一项声明。
    const realtimerenderingengine::Buffer* buffer(RenderGraphResourceHandle handle,
        realtimerenderingengine::BufferRange range) const;

private:
    friend class RenderGraph;
    struct Sample {
        RenderGraphResourceHandle handle;
        const realtimerenderingengine::Texture2D* texture;
    };
    std::vector<Sample> samples_;
    struct ImageRange {
        RenderGraphResourceHandle handle;
        const realtimerenderingengine::Texture2D* texture;
        realtimerenderingengine::TextureSubresourceRange range;
    };
    std::vector<ImageRange> images_;
    struct BufferedRange {
        RenderGraphResourceHandle handle;
        const realtimerenderingengine::Buffer* buffer;
        realtimerenderingengine::BufferRange range;
    };
    std::vector<BufferedRange> buffers_;
};

enum class RenderGraphPassPurpose { TextureOutput, SideEffect };

class RenderGraphPass {
public:
    RenderGraphPass(const char* name, std::vector<RenderGraphResourceAccess> resources,
        RenderGraphPassPurpose purpose = RenderGraphPassPurpose::TextureOutput)
        : name_(name ? name : "unnamed"), resources_(std::move(resources)), purpose_(purpose) {}
    virtual ~RenderGraphPass() = default;
    virtual RenderGraphPassResult execute(realtimerenderingengine::RenderContext* context,
        const RenderGraphPassInputs& inputs) = 0;
    const std::string& name() const { return name_; }
    const std::vector<RenderGraphResourceAccess>& resources() const { return resources_; }
    bool hasSideEffect() const { return purpose_ == RenderGraphPassPurpose::SideEffect; }

private:
    std::string name_;
    std::vector<RenderGraphResourceAccess> resources_;
    RenderGraphPassPurpose purpose_;
};

template<typename Execute>
class RenderGraphExecutePass final : public RenderGraphPass {
public:
    RenderGraphExecutePass(const char* name, std::vector<RenderGraphResourceAccess> resources, Execute execute,
        RenderGraphPassPurpose purpose = RenderGraphPassPurpose::TextureOutput)
        : RenderGraphPass(name, std::move(resources), purpose), execute_(std::move(execute)) {}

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
