#pragma once

#include <RHI/Texture2D.h>
#include <memory>
#include <optional>

NAMESPACE_START

// 文件图使用图片路径。内嵌图使用模型路径和 Assimp 的图片引用。
// 指定摘要时只接受相同字节，用于调整采样或恢复已有绑定，防止同名替换。
struct TextureSource {
    std::string path;
    std::string embedded;
    std::optional<std::uint64_t> digest;
    std::string key() const { return embedded.empty() ? path : "embedded:" + path + ":" + embedded; }
};

struct TextureVariant {
    TextureSource source;
    bool srgb = false;
    SamplerInfo sampler;
    bool valid() const;
};

NAMESPACE_END
