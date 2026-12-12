#pragma once

#include <Base/Constants.h>
#include <RHI/Geometry.h>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <array>
#include <cstddef>
#include <memory>
#include <vector>

NAMESPACE_START

class RenderContext;
struct MeshAsset;

struct MeshVertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec2 texCoords;
    glm::vec3 tangent;
    glm::vec3 bitangent;
    // 保留原有属性位置，第二套纹理坐标使用 location 5。缺失时不启用该属性。
    glm::vec2 texCoords1{0.f};
    // 可选属性 6、7 成对启用。关节是整数索引，权重是每分量 0 到 255 的定点数。
    std::array<std::uint16_t, 4> joints{};
    std::array<std::uint8_t, 4> weights{};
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
        bool hasTangents, bool hasTexCoords1 = false,
        IndexType indexType = IndexType::UInt32, bool hasSkin = false);
    ~MeshResource();

    MeshResource(const MeshResource&) = delete;
    MeshResource& operator=(const MeshResource&) = delete;

    const Geometry* geometry() const { return geometry_.get(); }
    bool isValid() const { return geometry_ != nullptr; }
    const VertexLayout& layout() const { return layout_; }
    bool hasUV(unsigned set) const { return set == 0 ? uv0_ : set == 1 && uv1_; }
    size_t vertexCount() const { return vertexCount_; }
    IndexType indexType() const { return indexType_; }
    size_t indexCount() const { return indexCount_; }

private:
    friend class AssetManager;
    MeshResource(const MeshResource& source, bool hasNormals, bool hasTangents, const std::vector<VertexPatch>& patches);
    bool matches(const RenderContext& context, const MeshAsset& source) const;

    RenderContext& context_; // 借用创建设备，所有几何版本都必须在设备之前释放。
    VertexLayout layout_;
    std::unique_ptr<Geometry> geometry_;
    size_t vertexCount_ = 0;
    size_t indexCount_ = 0;
    IndexType indexType_;
    bool uv0_ = false;
    bool uv1_ = false;
    bool normals_ = false;
    bool tangents_ = false;
    bool skin_ = false;
};

NAMESPACE_END
