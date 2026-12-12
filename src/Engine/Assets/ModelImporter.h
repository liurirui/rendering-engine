#pragma once

#include "AssetTypes.h"
#include "ImageDecode.h"
#include <unordered_map>

NAMESPACE_START

struct ModelImage {
    // 外部依赖为规范化路径，内嵌图为模型限定的键。编码数据不再借用 Assimp 内存。
    std::string embeddedName;
    EncodedImage embedded;
    std::uint64_t digest = 0;
    ImagePixels<unsigned char> decoded;
};

using TextureSlot = std::shared_ptr<Texture2D> Material::*;
struct ModelTextureBinding {
    std::size_t materialIndex;
    TextureSlot slot;
    std::string source;
    bool srgb;
};

// 仅包含 CPU 数据。绑定按源格式的回退优先级排列，同一图片只解码一次。
struct ModelImport {
    std::shared_ptr<ModelAsset> model = std::make_shared<ModelAsset>();
    std::unordered_map<std::string, ModelImage> images;
    std::vector<ModelTextureBinding> bindings;
};

// 保留文件上下文供 Assimp 解析伴随文件。失败返回空，缺图在对应图片中保留诊断。
std::unique_ptr<ModelImport> importModelAsset(const ModelSource& source);
inline std::unique_ptr<ModelImport> importModelAsset(const std::string& path) {
    return importModelAsset(ModelSource{path});
}

NAMESPACE_END
