#pragma once

#include "ModelImporter.h"
#include <string_view>

NAMESPACE_START

// 导入期临时副本只供 Assimp 读取。材质切片借用原始字节，不能超出本次 ModelFiles 的生命周期。
struct GltfInput {
    std::string parserBytes;
    bool useTextEntry = false;
    std::vector<std::string_view> materials;

    bool prepare(const EncodedImage& bytes);
    bool applyTransforms(ModelImport& model, bool flipUVs) const;
};

NAMESPACE_END
