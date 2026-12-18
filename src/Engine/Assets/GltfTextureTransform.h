#pragma once

#include "ModelImporter.h"
#include <array>
#include <functional>
#include <optional>
#include <string_view>

NAMESPACE_START

struct GltfNodeName {
    std::string_view name;
    std::optional<std::size_t> sourceIndex;
};

struct GltfNodeSource {
    std::optional<std::size_t> skinIndex;
    std::optional<std::size_t> meshIndex;
    std::optional<std::vector<float>> morphWeightOverrides;
    std::optional<ModelNodeTrs> restTrs;
};

struct GltfSkinVertex {
    std::array<std::uint16_t, 4> joints;
    std::array<std::uint8_t, 4> weights;
};

struct GltfMeshSkin {
    std::vector<MeshJoint> joints;
    std::vector<GltfSkinVertex> vertices;
};

// 导入期临时副本只供 Assimp 读取。材质切片借用原始字节，不能超出本次 ModelFiles 的生命周期。
struct GltfInput {
    std::string parserBytes;
    bool useTextEntry = false;
    std::vector<std::string_view> materials;
    std::vector<GltfNodeSource> sourceNodes;
    std::vector<std::string_view> sourceMeshes;
    bool hasMorphs = false;
    bool hasAnimations = false;

    bool prepare(const EncodedImage& bytes);
    bool applyMaterialExtensions(ModelImport& model, bool flipUVs) const;
    GltfNodeName nodeName(std::string_view importedName) const;
    bool readMorphTargets(const ModelAsset& model, const EncodedImage& bytes, const std::vector<std::size_t>& vertexCounts,
        const std::function<const EncodedImage&(const std::string&)>& readBuffer,
        std::vector<std::vector<MeshMorphTarget>>& targets) const;
    bool readSkins(const ModelAsset& model, const EncodedImage& bytes, const std::vector<std::size_t>& vertexCounts,
        const std::function<const EncodedImage&(const std::string&)>& readBuffer, std::vector<GltfMeshSkin>& skins) const;
    bool readAnimations(ModelAsset& model, const EncodedImage& bytes,
        const std::function<const EncodedImage&(const std::string&)>& readBuffer) const;
};

NAMESPACE_END
