#pragma once

#include <Renderer/RenderTarget.h>
#include <cstdint>
#include <limits>
#include <string>

// 值语义的图资源句柄，不暴露 RenderTarget 的所有权。仅在创建它的 RenderGraph
// 当帧内有效；跨帧保存结果必须通过 import/export 语义明确转为外部资源。
struct RenderGraphResourceHandle {
    static constexpr uint32_t InvalidIndex = (std::numeric_limits<uint32_t>::max)();
    uint32_t index = InvalidIndex;

    bool isValid() const { return index != InvalidIndex; }
    bool operator==(const RenderGraphResourceHandle& other) const { return index == other.index; }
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
    std::string name;
    RenderGraphResourceKind kind = RenderGraphResourceKind::External;
    RenderGraphTextureDesc desc;
    realtimerenderingengine::RenderTarget* target = nullptr; // 非拥有：External 由调用方拥有，Transient 由 Pool 拥有。
    const realtimerenderingengine::Texture2D* texture = nullptr;
    const void* externalIdentity = nullptr;
    bool written = false;
    int firstUsePass = -1;
    int lastUsePass = -1;
};
