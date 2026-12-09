#pragma once

#include <Base/Constants.h>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <cstddef>
#include <memory>
#include <vector>

NAMESPACE_START

class RenderContext;
class Geometry;

struct MeshVertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec2 texCoords;
    glm::vec3 tangent;
    glm::vec3 bitangent;
};

// 一个 MeshAsset 对应的 GPU 几何资源。多个场景 Mesh 实例共享它；Transform 属于实例，
// MaterialAsset 属于导入材质资源。
class MeshResource final {
public:
    MeshResource(RenderContext& renderContext,
        const std::vector<MeshVertex>& vertices,
        const std::vector<unsigned int>& indices,
        bool hasNormals,
        bool hasTexCoords,
        bool hasTangents);
    ~MeshResource();

    MeshResource(const MeshResource&) = delete;
    MeshResource& operator=(const MeshResource&) = delete;

    const Geometry* geometry() const { return geometry_.get(); }
    bool isValid() const { return geometry_ != nullptr; }
    size_t vertexCount() const { return vertexCount_; }
    size_t indexCount() const { return indexCount_; }

private:
    std::unique_ptr<Geometry> geometry_;
    size_t vertexCount_ = 0;
    size_t indexCount_ = 0;
};

NAMESPACE_END
