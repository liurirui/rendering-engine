#pragma once

#include <Assets/ModelDeformation.h>
#include <Assets/MeshRange.h>
#include <Base/Bounds.h>
#include <memory>
#include <optional>

NAMESPACE_START

struct MeshAsset;

struct MeshPose {
    // 列向量。每项直接把网格的绑定局部位置变换到当前网格局部空间。
    std::vector<glm::mat4> joints;
    std::vector<float> morphWeights;
};

struct MeshDeformationFrame {
    std::shared_ptr<const MeshAsset> geometry;
    // 为空表示此帧缺失有效的节点绑定或空间变换。
    std::optional<MeshPose> pose;
};

struct VertexMorphDelta {
    glm::vec3 position{0.f};
    glm::vec3 normal{0.f};
    glm::vec3 tangent{0.f};
};

struct DeformedVertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec3 tangent;
    glm::vec3 bitangent;
};

// 网格与各关节必须在同一坐标空间，且相对变换完成前保留双精度。关节按绑定表排序。
// 输出仅含可直接用于顶点输入的单精度网格局部调色板。
std::optional<MeshPose> makeMeshPose(const MeshDeformation& deformation, const glm::dmat4& meshTransform,
    const std::vector<glm::dmat4>& jointTransforms, const std::vector<float>& weights);
std::optional<VertexMorphDelta> blendVertexMorph(const MeshDeformation& deformation,
    const std::vector<float>& weights, std::size_t vertexIndex);
std::optional<DeformedVertex> deformMeshVertex(const MeshAsset& geometry, const MeshPose& pose, std::size_t vertexIndex);
// 几何版本与索引段不变时可复用。没有 morph 时可合并位置与关节输入均相同的顶点。
std::vector<std::uint32_t> meshBoundsVertexIndices(const MeshAsset& geometry, MeshRange range);
// 当前索引范围在世界空间的保守界，包含着色器形变与实例变换的舍入。
Bounds posedMeshBounds(const MeshAsset& geometry, const MeshPose& pose, MeshRange range, const glm::mat4& world);
Bounds posedMeshBoundsForVertices(const MeshAsset& geometry, const MeshPose& pose, const std::vector<std::uint32_t>& vertices,
    const glm::mat4& world);

NAMESPACE_END
