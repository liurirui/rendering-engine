#include "MeshBasis.h"
#include "AssetTypes.h"

#include <cmath>
#include <vector>

NAMESPACE_START

namespace {

struct Basis {
    glm::dvec3 normal{0};
    glm::dvec3 tangent{0};
    glm::dvec3 bitangent{0};
};

struct Contribution {
    Basis sum;
    bool selected = false;
    bool referenced = false;
};

bool finiteVector(const glm::dvec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// 面法线长度是三角形面积的两倍。切线也按此加权，避免 UV 密度改变邻面的相对权重。
bool faceBasis(const MeshVertex& a, const MeshVertex& b, const MeshVertex& c, bool tangents, Basis& basis) {
    const auto edge1 = glm::dvec3(b.position) - glm::dvec3(a.position);
    const auto edge2 = glm::dvec3(c.position) - glm::dvec3(a.position);
    basis.normal = glm::cross(edge1, edge2);
    if (!finiteVector(basis.normal)) return false;
    if (!tangents) return true;

    const auto uv1 = glm::dvec2(b.texCoords) - glm::dvec2(a.texCoords);
    const auto uv2 = glm::dvec2(c.texCoords) - glm::dvec2(a.texCoords);
    const double determinant = uv1.x * uv2.y - uv2.x * uv1.y;
    if (!std::isfinite(determinant)) return false;
    if (!determinant) return true; // 退化 UV 只贡献法线。

    // 归一化后雅可比行列式只保留符号，镜像 UV 仍能得到正确的手性。
    const double weight = std::copysign(glm::length(basis.normal), determinant);
    basis.tangent = weight * glm::normalize(edge1 * uv2.y - edge2 * uv1.y);
    basis.bitangent = weight * glm::normalize(edge2 * uv1.x - edge1 * uv2.x);
    return finiteVector(basis.tangent) && finiteVector(basis.bitangent);
}

bool writeTangents(MeshVertex& vertex, const glm::dvec3& normal, const glm::dvec3& tangent,
    const glm::dvec3& bitangent, std::optional<bool> mirrored = {}) {
    if (!finiteVector(tangent) || !finiteVector(bitangent)) return false;
    auto projected = tangent - normal * glm::dot(normal, tangent);
    // 切线相消、UV 退化或旧切线平行于新法线时，沿用着色器的正交基选择。
    if (glm::length(projected) <= 1e-12 * glm::length(tangent)) {
        const auto up = std::abs(normal.y) < .999 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
        projected = glm::cross(up, normal);
    }
    const auto t = glm::normalize(projected);
    const auto b = glm::cross(normal, t);
    vertex.tangent = glm::vec3(t);
    // 旧基底无法给出手性时按投影后的方向判断，副切线也无有效投影时取正手性。
    vertex.bitangent = glm::vec3(mirrored.value_or(glm::dot(b, bitangent) < 0) ? -b : b);
    return true;
}

} // 匿名命名空间结束

bool rebuildMeshBasis(MeshAsset& candidate, const MeshBasisEdit& edit) {
    const bool normals = edit.mode == MeshBasisMode::Normals || edit.mode == MeshBasisMode::NormalsAndTangents;
    const bool tangents = edit.mode == MeshBasisMode::Tangents || edit.mode == MeshBasisMode::NormalsAndTangents;
    if ((!normals && !tangents) || !candidate.bvh || !edit.surface.valid(candidate.indices.size()) ||
        !edit.surface.indexCount || (tangents && !candidate.hasTexCoords) || (!normals && !candidate.hasNormals))
        return false;

    const auto first = edit.surface.firstIndex / 3;
    const auto end = first + edit.surface.indexCount / 3;
    const auto inSurface = [&](std::uint32_t face) { return face >= first && face < end; };
    if (edit.face && !inSurface(*edit.face)) return false;
    const auto selected = [&](std::uint32_t face) { return inSurface(face) && (!edit.face || *edit.face == face); };
    const bool initializeNormals = normals && !candidate.hasNormals;
    const bool initializeTangents = tangents && !candidate.hasTangents;
    const bool initialize = initializeNormals || initializeTangents;

    std::vector<Contribution> contributions(candidate.vertices.size());
    const auto& active = candidate.bvh->activeFaces();
    for (const auto face : active) {
        if (!selected(face)) continue;
        for (unsigned j = 0; j < 3; ++j)
            contributions[candidate.indices[3 * face + j]].selected = true;
    }

    // 对选中顶点只平滑本级范围内的邻面。首次生成属性时，其余顶点使用所有引用它的有效面。
    bool usable = false;
    for (const auto face : active) {
        const auto* indices = candidate.indices.data() + 3 * face;
        const auto contributes = [&](unsigned i) {
            return contributions[i].selected ? inSurface(face) : initialize;
        };
        if (!contributes(indices[0]) && !contributes(indices[1]) && !contributes(indices[2])) continue;
        Basis basis;
        if (!faceBasis(candidate.vertices[indices[0]], candidate.vertices[indices[1]], candidate.vertices[indices[2]],
            tangents, basis)) return false;
        if (selected(face) && (!tangents || basis.tangent != glm::dvec3(0))) usable = true;
        for (unsigned j = 0; j < 3; ++j) {
            const auto index = indices[j];
            if (!contributes(index)) continue;
            auto& entry = contributions[index];
            entry.referenced = true;
            entry.sum.normal += basis.normal;
            entry.sum.tangent += basis.tangent;
            entry.sum.bitangent += basis.bitangent;
        }
    }
    if (!usable) return false;

    for (std::size_t i = 0; i < contributions.size(); ++i) {
        const auto& entry = contributions[i];
        if (!entry.selected && !initialize) continue;
        auto& vertex = candidate.vertices[i];
        const bool updateNormal = initializeNormals || (entry.selected && normals);
        // 孤立顶点也要初始化新属性，不能从未启用的顶点字段读取旧值。
        glm::dvec3 normal(0, 0, 1);
        if (entry.referenced || !updateNormal) {
            normal = updateNormal ? entry.sum.normal : glm::dvec3(vertex.normal);
            if (!finiteVector(normal) || normal == glm::dvec3(0)) return false;
            normal = glm::normalize(normal);
        }
        if (initializeTangents || (entry.selected && tangents)) {
            if (!writeTangents(vertex, normal, entry.sum.tangent, entry.sum.bitangent)) return false;
        } else if (updateNormal && candidate.hasTangents) {
            // 只旋转法线时先从完整旧基底保留手性。新法线可能与旧副切线平行。
            std::optional<bool> mirrored;
            if (candidate.hasNormals) {
                const auto axis = glm::cross(glm::dvec3(vertex.normal), glm::dvec3(vertex.tangent));
                const auto orientation = glm::dot(axis, glm::dvec3(vertex.bitangent));
                if (std::isfinite(orientation) && orientation != 0) mirrored = orientation < 0;
            }
            if (!writeTangents(vertex, normal, vertex.tangent, vertex.bitangent, mirrored)) return false;
        }
        if (updateNormal) vertex.normal = glm::vec3(normal);
    }
    candidate.hasNormals |= normals;
    candidate.hasTangents |= tangents;
    return true;
}

NAMESPACE_END
