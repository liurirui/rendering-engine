#pragma once

#include <Base/Constants.h>
#include <Base/Bounds.h>
#include "MeshResource.h"
#include "MeshBVH.h"
#include "AssetIdentity.h"
#include "Material.h"
#include <memory>
#include <string>
#include <vector>
#include <glm/glm.hpp>

NAMESPACE_START

struct MeshAsset {
    // MeshAsset 只描述导入后的共享 CPU 几何、局部包围盒和材质引用；resource 是可共享的 GPU 表示。
    std::string name;
    std::vector<MeshVertex> vertices;
    std::vector<unsigned int> indices;
    Bounds localBounds;
    bool hasNormals = false;
    bool hasTexCoords = false;
    bool hasTangents = false;
    std::shared_ptr<MaterialAsset> material;
    std::shared_ptr<MeshResource> resource;
    // 只用于跨版本匹配，缺名或重复名称保留空键。
    std::string meshKey;
    std::string materialKey;
    bool hasTexCoords1 = false;
    IndexType indexType = IndexType::UInt32;
    bool hasSkin = false;
    // 发布后几何只读。变更顶点或索引时在候选副本上重建，成功后才能整体交给场景。
    std::shared_ptr<const MeshBVH> bvh;
    bool rebuildGeometry() {
        auto candidate = std::make_shared<MeshBVH>();
        if (!candidate->build(*this)) {
            bvh.reset();
            localBounds = {};
            return false;
        }
        localBounds = candidate->bounds();
        bvh = std::move(candidate);
        return true;
    }
    std::size_t uploadBytes() const {
        return vertices.size() * sizeof(MeshVertex) + indices.size() * indexSize(indexType);
    }
};

struct ModelNodeAsset {
    // localTransform 保存 Assimp 节点矩阵，不能在实例化时丢弃，否则 FBX/glTF 层级会变形。
    std::string name;
    glm::mat4 localTransform = glm::mat4(1.0f);
    std::vector<size_t> meshIndices;
    std::vector<std::shared_ptr<ModelNodeAsset>> children;
    // 自动生成的序号名称仍可显示，但不能用于跨版本匹配该节点及其后代。
    bool generatedName = false;
};

struct ModelAsset : std::enable_shared_from_this<ModelAsset> {
    ModelVersion version;
    std::string sourcePath;
    size_t transformedNodeCount = 0;
    std::vector<std::shared_ptr<MeshAsset>> meshes;
    std::vector<std::shared_ptr<MaterialAsset>> materials;
    std::shared_ptr<ModelNodeAsset> root;
};

NAMESPACE_END
