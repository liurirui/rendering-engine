#pragma once

#include <Renderer/RenderTarget.h>
#include <cstdint>
#include <limits>
#include <string>

// 值语义的图资源句柄，不暴露 RenderTarget 的所有权。仅在创建它的 RenderGraph
// 当帧内有效。跨帧使用的纹理由调用方持有并重新导入。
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

enum class RenderGraphResourceKind {
    External,
    Transient
};

struct RenderGraphResource {
    enum class Contents { Undefined, Imported, Written };

    std::string name;
    RenderGraphResourceKind kind = RenderGraphResourceKind::External;
    RenderGraphTextureDesc desc;
    realtimerenderingengine::TextureDesc textureDesc;
    realtimerenderingengine::RenderTarget* target = nullptr; // 非拥有：External 由调用方拥有，Transient 由 Pool 拥有。
    const realtimerenderingengine::Texture2D* texture = nullptr;
    bool initialized = false;
    std::vector<Contents> contents;
};
