#pragma once

#include <Assets/AssetTypes.h>
#include <Assets/MeshBasis.h>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace realtimerenderingengine {

inline void verifyMeshBasis() {
    const auto check = [](bool ok, const char* message) {
        if (!ok) throw std::runtime_error(message);
    };
    const auto nearVector = [](glm::vec3 a, glm::vec3 b) { return glm::length(a - b) < 1e-5f; };
    const glm::vec3 x(1, 0, 0), y(0, 1, 0), z(0, 0, 1);
    MeshAsset mesh;
    mesh.hasTexCoords = mesh.hasNormals = mesh.hasTangents = true;
    const auto append = [&](glm::vec3 point, glm::vec2 uv) {
        MeshVertex vertex{};
        vertex.position = point;
        vertex.normal = -x;
        vertex.tangent = y;
        vertex.bitangent = -z;
        vertex.texCoords = uv;
        mesh.vertices.push_back(vertex);
    };
    append({0, 0, 0}, {0, 0});
    append(x, {1, 0});
    append(y, {0, 1});
    append(2.f * z, {0, -1});
    append(2.f * x, {2, 0});
    append(3.f * y, {0, 3});
    append({8, 8, 8}, {0, 0}); // 孤立顶点。
    mesh.indices = {0, 4, 5, 0, 1, 2, 0, 3, 1, 3, 3, 1};
    check(mesh.rebuildGeometry(), "basis fixture failed to build");
    const MeshBasisEdit local{{3, 9}, 1, MeshBasisMode::NormalsAndTangents};
    // 选中面 1，段内邻面 2 的面积是它的两倍。面 0 虽共用顶点，却不属于所选段。
    const auto weighted = glm::normalize(z + 2.f * y);
    auto edited = mesh;
    check(rebuildMeshBasis(edited, local), "local basis edit failed");
    for (auto i : {0, 1, 2}) {
        const auto& v = edited.vertices[i];
        const auto expected = i == 2 ? z : weighted;
        check(nearVector(v.normal, expected) && nearVector(v.tangent, x) &&
            nearVector(v.bitangent, glm::cross(expected, x)), "local smoothing ignored area or segment boundaries");
    }
    for (auto i : {3, 4, 5, 6}) {
        const auto& v = edited.vertices[i];
        check(v.normal == -x && v.tangent == y && v.bitangent == -z, "unselected basis changed");
    }

    auto normals = mesh;
    normals.vertices[2].tangent = x + z;
    normals.vertices[2].bitangent = -y;
    check(rebuildMeshBasis(normals, {{3, 9}, std::nullopt, MeshBasisMode::Normals}) &&
        nearVector(normals.vertices[3].normal, y) && nearVector(normals.vertices[2].tangent, x) &&
        nearVector(normals.vertices[2].bitangent, -y), "normal edit lost orthogonality or handedness");

    // 新法线与旧副切线平行，不能用新法线和旧切线架的混合积推断手性。
    for (float sign : {-1.f, 1.f}) {
        auto rotated = mesh;
        rotated.vertices[2].texCoords = {0, sign};
        for (auto& v : rotated.vertices) {
            v.normal = y;
            v.tangent = x;
            v.bitangent = -sign * z;
        }
        check(rebuildMeshBasis(rotated, {{3, 3}, 1, MeshBasisMode::Normals}) &&
            rotated.vertices[2].normal == z && rotated.vertices[2].tangent == x &&
            rotated.vertices[2].bitangent == sign * y, "rotated normal lost the original tangent handedness");
    }
    auto isolated = mesh;
    isolated.hasTangents = false;
    isolated.vertices.back().normal = x;
    check(rebuildMeshBasis(isolated, {{3, 3}, 1, MeshBasisMode::Tangents}) &&
        glm::dot(isolated.vertices.back().tangent, x) == 0 &&
        nearVector(glm::cross(x, isolated.vertices.back().tangent), isolated.vertices.back().bitangent),
        "isolated vertex tangent ignored its original normal");

    auto tangents = mesh;
    for (auto& v : tangents.vertices) v.normal = z;
    tangents.vertices[1].texCoords = {-1, 0};
    check(rebuildMeshBasis(tangents, {{3, 3}, 1, MeshBasisMode::Tangents}) &&
        tangents.vertices[0].normal == z && nearVector(tangents.vertices[0].tangent, -x) &&
        nearVector(tangents.vertices[0].bitangent, y), "mirrored UV0 lost tangent handedness");
    // 面 0 的 U 轴沿 +Y，面积为面 1 的六倍。放大 UV 尺度不应削弱面积权重。
    tangents.vertices[1].texCoords = {1, 0};
    tangents.vertices[4].texCoords = {0, -200};
    tangents.vertices[5].texCoords = {300, 0};
    check(rebuildMeshBasis(tangents, {{0, 6}, 1, MeshBasisMode::Tangents}) &&
        nearVector(tangents.vertices[0].tangent, glm::normalize(x + 6.f * y)), "tangent smoothing used UV density");

    auto missing = mesh;
    missing.hasNormals = missing.hasTangents = false;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (auto& v : missing.vertices) v.normal = v.tangent = v.bitangent = glm::vec3(nan);
    check(!rebuildMeshBasis(missing, {{3, 3}, 1, MeshBasisMode::Tangents}), "missing normal accepted");
    check(rebuildMeshBasis(missing, local) && missing.hasNormals && missing.hasTangents &&
        nearVector(missing.vertices[0].normal, weighted) && nearVector(missing.vertices[3].normal, y),
        "first basis generation mixed surface and other levels");
    for (const auto& v : missing.vertices) {
        check(std::abs(glm::length(v.normal) - 1.f) < 1e-5f && std::abs(glm::length(v.tangent) - 1.f) < 1e-5f &&
            nearVector(glm::cross(v.normal, v.tangent), v.bitangent), "new attribute exposed an uninitialized vertex");
    }

    auto invalid = mesh;
    check(!rebuildMeshBasis(invalid, {{3, 9}, 0, MeshBasisMode::Normals}) &&
        !rebuildMeshBasis(invalid, {{3, 9}, 3, MeshBasisMode::Normals}) &&
        !rebuildMeshBasis(invalid, {{3, 0}, std::nullopt, MeshBasisMode::Normals}) &&
        !rebuildMeshBasis(invalid, {{3, 12}, 1, MeshBasisMode::Normals}) &&
        !rebuildMeshBasis(invalid, {{1, 3}, 1, MeshBasisMode::Normals}) &&
        !rebuildMeshBasis(invalid, {{3, 3}, 1, static_cast<MeshBasisMode>(99)}), "invalid surface, face or mode accepted");
    invalid.hasTexCoords = false;
    check(!rebuildMeshBasis(invalid, local), "missing UV0 accepted");
    invalid.hasTexCoords = true;
    invalid.vertices[2].texCoords = {0, 0};
    check(!rebuildMeshBasis(invalid, local), "selected face with collapsed UV0 accepted");
    invalid.vertices[2].texCoords = {nan, 0};
    check(!rebuildMeshBasis(invalid, local), "non-finite UV0 accepted");
    invalid = mesh;
    invalid.vertices[0].normal = glm::vec3(nan);
    check(!rebuildMeshBasis(invalid, {{3, 3}, 1, MeshBasisMode::Tangents}), "non-finite input normal accepted");
}

}
