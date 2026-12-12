#include "MeshPose.h"

#include <Assets/AssetTypes.h>
#include <Assets/MeshResource.h>
#include <cmath>

NAMESPACE_START

namespace {
template<class Component>
bool finite(const glm::vec<3, Component>& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

bool finiteAffine(const glm::dmat4& value) {
    return finite(glm::dvec3(value[0])) && finite(glm::dvec3(value[1])) &&
        finite(glm::dvec3(value[2])) && finite(glm::dvec3(value[3])) &&
        value[0].w == 0. && value[1].w == 0. && value[2].w == 0. && value[3].w == 1.;
}

glm::vec3 unitOr(glm::dvec3 value, const glm::vec3& fallback) {
    const auto length = glm::length(value);
    return std::isfinite(length) && length > 0. ? glm::vec3(value / length) : fallback;
}

glm::vec3 perpendicular(const glm::vec3& unit) {
    const auto axis = std::abs(unit.y) < .999f ? glm::vec3(0.f, 1.f, 0.f) : glm::vec3(1.f, 0.f, 0.f);
    return glm::normalize(glm::cross(axis, unit));
}

glm::vec3 deformNormal(const glm::dmat3& linear, const glm::vec3& normal) {
    // 方向归一化时可省略行列式的绝对值。保留符号，结果与逆转置的方向一致。
    const glm::dmat3 cofactors{glm::cross(linear[1], linear[2]), glm::cross(linear[2], linear[0]),
        glm::cross(linear[0], linear[1])};
    const auto determinant = glm::dot(linear[0], cofactors[0]);
    const auto relativeScale = glm::length(linear[0]) * glm::length(linear[1]) * glm::length(linear[2]);
    if (std::abs(determinant) <= 1e-6 * relativeScale) return normal;
    const double orientation = determinant < 0. ? -1. : 1.;
    return unitOr(orientation * (cofactors * glm::dvec3(normal)), normal);
}
}

std::optional<MeshPose> makeMeshPose(const MeshDeformation& deformation, const glm::dmat4& meshTransform,
    const std::vector<glm::dmat4>& jointTransforms, const std::vector<float>& weights) {
    if (weights.size() != deformation.morphTargets.size() || jointTransforms.size() != deformation.joints.size()) return {};
    for (const auto weight : weights)
        if (!std::isfinite(weight)) return {};
    MeshPose pose;
    pose.morphWeights = weights;
    if (jointTransforms.empty()) return pose;

    if (!finiteAffine(meshTransform)) return {};
    if (glm::determinant(glm::dmat3(meshTransform)) == 0.) return {};
    const auto meshFromCommon = glm::inverse(meshTransform);
    pose.joints.reserve(jointTransforms.size());
    for (std::size_t i = 0; i < jointTransforms.size(); ++i) {
        const glm::dmat4 inverseBind(deformation.joints[i].inverseBind);
        if (!finiteAffine(jointTransforms[i]) || !finiteAffine(inverseBind)) return {};
        const glm::mat4 local(meshFromCommon * jointTransforms[i] * inverseBind);
        if (!finite(glm::vec3(local[0])) || !finite(glm::vec3(local[1])) ||
            !finite(glm::vec3(local[2])) || !finite(glm::vec3(local[3]))) return {};
        // 上述输入均为仿射矩阵。消除通用求逆对最后一行的舍入。
        pose.joints.emplace_back(glm::vec4(glm::vec3(local[0]), 0.f), glm::vec4(glm::vec3(local[1]), 0.f),
            glm::vec4(glm::vec3(local[2]), 0.f), glm::vec4(glm::vec3(local[3]), 1.f));
    }
    return pose;
}

std::optional<VertexMorphDelta> blendVertexMorph(const MeshDeformation& deformation,
    const std::vector<float>& weights, std::size_t vertexIndex) {
    if (weights.size() != deformation.morphTargets.size()) return {};
    VertexMorphDelta delta;
    for (std::size_t i = 0; i < weights.size(); ++i) {
        if (weights[i] == 0.f) continue;
        const auto& target = deformation.morphTargets[i];
        const auto accumulate = [vertexIndex, weight = weights[i]](glm::vec3& sum, const auto& stream) {
            if (stream.empty()) return true;
            if (vertexIndex >= stream.size()) return false;
            sum += stream[vertexIndex] * weight;
            return finite(sum);
        };
        if (!accumulate(delta.position, target.positionDeltas) || !accumulate(delta.normal, target.normalDeltas) ||
            !accumulate(delta.tangent, target.tangentDeltas)) return {};
    }
    return delta;
}

std::optional<DeformedVertex> deformMeshVertex(const MeshAsset& geometry, const MeshPose& pose, std::size_t vertexIndex) {
    if (vertexIndex >= geometry.vertices.size() || !geometry.deformation) return {};
    const auto morph = blendVertexMorph(*geometry.deformation, pose.morphWeights, vertexIndex);
    if (!morph) return {};
    const auto& source = geometry.vertices[vertexIndex];
    glm::dmat4 skin(0.);
    unsigned weightSum = 0;
    for (std::size_t i = 0; i < source.weights.size(); ++i) {
        const auto weight = source.weights[i];
        if (!weight) continue;
        const auto joint = source.joints[i];
        if (joint >= pose.joints.size()) return {};
        skin += double(weight) * glm::dmat4(pose.joints[joint]);
        weightSum += weight;
    }
    if (weightSum) skin /= double(weightSum);
    else skin = glm::dmat4(1.);

    const auto position = glm::vec3(skin * glm::dvec4(glm::dvec3(source.position) + glm::dvec3(morph->position), 1.));
    if (!finite(position)) return {};
    const auto baseNormal = unitOr(glm::dvec3(source.normal), glm::vec3(0.f, 0.f, 1.f));
    const auto morphNormal = unitOr(glm::dvec3(source.normal) + glm::dvec3(morph->normal), baseNormal);
    const double baseHandedness = glm::dot(glm::cross(source.normal, source.tangent), source.bitangent) < 0.f ? -1. : 1.;
    const glm::dvec3 morphTangent = glm::dvec3(source.tangent) + glm::dvec3(morph->tangent);
    const glm::dmat3 linear(skin);
    const auto normal = deformNormal(linear, morphNormal);
    const auto rawTangent = linear * morphTangent;
    const glm::dvec3 n(normal);
    const auto tangent = unitOr(rawTangent - n * glm::dot(n, rawTangent), perpendicular(normal));
    const auto binormal = glm::cross(normal, tangent);
    const auto rawBitangent = linear * (glm::cross(glm::dvec3(morphNormal), morphTangent) * baseHandedness);
    const auto orientation = glm::dot(glm::dvec3(binormal), rawBitangent);
    const float handedness = orientation == 0. ? float(baseHandedness) : orientation < 0. ? -1.f : 1.f;
    return DeformedVertex{position, normal, tangent, binormal * handedness};
}

NAMESPACE_END
