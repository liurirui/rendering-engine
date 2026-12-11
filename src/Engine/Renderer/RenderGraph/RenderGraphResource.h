#pragma once

#include <Renderer/RenderTarget.h>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

// 图资源句柄仅在创建它的 RenderGraph 当帧内有效。跨帧资源由调用方持有并重新导入。
struct RenderGraphResourceHandle {
    static constexpr uint32_t InvalidIndex = (std::numeric_limits<uint32_t>::max)();
    uint32_t index = InvalidIndex;
    std::uint64_t frame = 0;

    bool isValid() const { return index != InvalidIndex && frame != 0; }
    bool operator==(const RenderGraphResourceHandle& other) const { return index == other.index && frame == other.frame; }
    bool operator!=(const RenderGraphResourceHandle& other) const { return !(*this == other); }
};

struct RenderGraphTextureDesc {
    realtimerenderingengine::RenderTargetDesc target;
};

struct RenderGraphFramebufferHandle {
    std::size_t index = 0;
    std::uint64_t frame = 0;
};

struct RenderGraphFramebufferViews {
    std::vector<RenderGraphResourceHandle> colors;
    RenderGraphResourceHandle depth;
    RenderGraphFramebufferHandle framebuffer;
};

struct RenderGraphExportHandle {
    std::size_t index = 0;
    std::uint64_t frame = 0;
};

struct RenderGraphPassHandle {
    std::size_t index = 0;
    std::uint64_t frame = 0;
};

struct RenderGraphResource {
    struct Contents {
        enum class Origin { Undefined, Imported, Pass };
        Origin origin = Origin::Undefined;
        std::size_t writer = 0; // 仅当内容来自 Pass 时有效。
    };

    struct ImportedBuffer {
        struct InitialRange {
            realtimerenderingengine::BufferRange range;
            realtimerenderingengine::BufferAccess previous;
            bool initialized;
        };
        const realtimerenderingengine::Buffer* native = nullptr;
        // 声明的范围端点将缓冲区划为不重叠区段。内容和同步各按区段独立跟踪。
        std::vector<std::size_t> boundaries;
        std::vector<InitialRange> initialRanges;
        std::vector<realtimerenderingengine::BufferAccess> accesses;
    };

    std::string name;
    std::optional<std::size_t> transientFramebuffer;
    realtimerenderingengine::TextureDesc textureDesc;
    const realtimerenderingengine::Texture2D* texture = nullptr;
    std::optional<ImportedBuffer> buffer;
    std::vector<Contents> initialContents; // 未声明外部内容时为空。
    std::vector<Contents> contents;
};
