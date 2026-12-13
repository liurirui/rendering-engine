#include "MeshPose.h"

#include <Assets/AssetTypes.h>
#include <Assets/MeshResource.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <tuple>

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

std::optional<glm::dmat4> vertexSkinMatrix(const MeshVertex& vertex, const MeshPose& pose, glm::dmat4* uncertainty = nullptr) {
    glm::dmat4 skin(0.);
    unsigned weightSum = 0;
    unsigned influenceCount = 0;
    for (std::size_t i = 0; i < vertex.weights.size(); ++i) {
        const auto weight = vertex.weights[i];
        if (!weight) continue;
        const auto joint = vertex.joints[i];
        if (joint >= pose.joints.size()) return {};
        const glm::dmat4 weightedJoint = double(weight) * glm::dmat4(pose.joints[joint]);
        skin += weightedJoint;
        weightSum += weight;
        ++influenceCount;
        if (uncertainty)
            for (glm::length_t column = 0; column < 4; ++column)
                (*uncertainty)[column] += glm::abs(weightedJoint[column]);
    }
    if (uncertainty) {
        // 满权重单关节直接使用原矩阵。其余路径为 UNorm 解码、四项乘加和归一化保留舍入量。
        *uncertainty = weightSum == 255 && influenceCount == 1 ? glm::dmat4(0.) :
            *uncertainty * (16. * std::numeric_limits<float>::epsilon() / (std::max)(1u, weightSum));
    }
    return weightSum ? skin / double(weightSum) : glm::dmat4(1.);
}

struct PositionInterval {
    glm::dvec4 min;
    glm::dvec4 max;
};

double shaderRound(double value) {
    return static_cast<float>(value);
}

double floatDotEndpoint(double a, double b, bool upper) {
    // 两项乘加可以分别舍入，也可保留其中一次乘法的精度后融合。
    const auto endpoints = {a + b, shaderRound(a + b), shaderRound(shaderRound(a) + b),
        shaderRound(a + shaderRound(b)), shaderRound(shaderRound(a) + shaderRound(b))};
    return upper ? (std::max)(endpoints) : (std::min)(endpoints);
}

PositionInterval transformPositionInterval(const PositionInterval& in, const glm::dmat4& matrix,
    const glm::dmat4& matrixError) {
    constexpr double roundoff = 8. * std::numeric_limits<float>::epsilon();
    constexpr double underflow = 8. * (std::numeric_limits<float>::min)();
    PositionInterval out{};
    for (glm::length_t row = 0; row < 4; ++row) {
        std::array<double, 4> lows{}, highs{};
        std::size_t count = 0;
        double absoluteSum = 0.;
        for (glm::length_t column = 0; column < 4; ++column) {
            const double coefficient = matrix[column][row];
            const double a = coefficient * in.min[column];
            const double b = coefficient * in.max[column];
            const double inputSize = (std::max)(std::abs(in.min[column]), std::abs(in.max[column]));
            const double error = matrixError[column][row] * inputSize;
            const double lo = (std::min)(a, b) - error, hi = (std::max)(a, b) + error;
            if (lo == 0. && hi == 0.) continue;
            lows[count] = lo;
            highs[count++] = hi;
            absoluteSum += (std::max)(std::abs(lo), std::abs(hi));
            out.min[row] += lo;
            out.max[row] += hi;
        }
        if (count > 2) {
            const double error = roundoff * absoluteSum;
            out.min[row] -= error;
            out.max[row] += error;
        } else {
            // 对角缩放加平移常发生大数抵消。分别求两端的浮点结果，避免按原坐标的量级放大范围。
            out.min[row] = floatDotEndpoint(lows[0], lows[1], false);
            out.max[row] = floatDotEndpoint(highs[0], highs[1], true);
        }
        // 某些设备将次正规数视为零。
        if (count) {
            out.min[row] -= underflow;
            out.max[row] += underflow;
        }
    }
    return out;
}

float outwardFloat(double value, bool upper) {
    constexpr auto limit = (std::numeric_limits<float>::max)();
    const float rounded = float(std::clamp(value, -double(limit), double(limit)));
    if ((upper && rounded < value && rounded < limit) || (!upper && rounded > value && rounded > -limit))
        return std::nextafter(rounded, upper ? limit : -limit);
    return rounded;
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
    const auto skin = vertexSkinMatrix(source, pose);
    if (!skin) return {};

    const auto position = glm::vec3(*skin * glm::dvec4(glm::dvec3(source.position) + glm::dvec3(morph->position), 1.));
    if (!finite(position)) return {};
    const auto baseNormal = unitOr(glm::dvec3(source.normal), glm::vec3(0.f, 0.f, 1.f));
    const auto morphNormal = unitOr(glm::dvec3(source.normal) + glm::dvec3(morph->normal), baseNormal);
    const double baseHandedness = glm::dot(glm::cross(source.normal, source.tangent), source.bitangent) < 0.f ? -1. : 1.;
    const glm::dvec3 morphTangent = glm::dvec3(source.tangent) + glm::dvec3(morph->tangent);
    const glm::dmat3 linear(*skin);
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

std::vector<std::uint32_t> meshBoundsVertexIndices(const MeshAsset& geometry, MeshRange range) {
    if (!geometry.deformation || !range.valid(geometry.indices.size())) return {};
    std::vector<std::uint32_t> vertices;
    std::vector<bool> visited(geometry.vertices.size());
    const auto end = std::size_t(range.firstIndex) + range.indexCount;
    for (std::size_t i = range.firstIndex; i < end; ++i) {
        const auto index = geometry.indices[i];
        if (index >= geometry.vertices.size()) return {};
        if (visited[index]) continue;
        if (!finite(geometry.vertices[index].position)) return {};
        vertices.push_back(index);
        visited[index] = true;
    }
    if (geometry.deformation->morphTargets.empty()) {
        // 蒙皮资产须保留源顶点。法线、UV 等属性的接缝并不增加位置计算所需的顶点。
        const auto positionInput = [&](std::uint32_t index) {
            const auto& vertex = geometry.vertices[index];
            return std::tie(vertex.position.x, vertex.position.y, vertex.position.z, vertex.joints, vertex.weights);
        };
        std::sort(vertices.begin(), vertices.end(), [&](auto a, auto b) { return positionInput(a) < positionInput(b); });
        vertices.erase(std::unique(vertices.begin(), vertices.end(), [&](auto a, auto b) {
            return positionInput(a) == positionInput(b);
        }), vertices.end());
    }
    return vertices;
}

Bounds posedMeshBounds(const MeshAsset& geometry, const MeshPose& pose, MeshRange range, const glm::mat4& world) {
    return posedMeshBoundsForVertices(geometry, pose, meshBoundsVertexIndices(geometry, range), world);
}

Bounds posedMeshBoundsForVertices(const MeshAsset& geometry, const MeshPose& pose, const std::vector<std::uint32_t>& vertices,
    const glm::mat4& world) {
    Bounds bounds;
    if (!geometry.deformation) return bounds;
    const glm::dmat4 worldFromMesh(world);
    for (const auto index : vertices) {
        if (index >= geometry.vertices.size()) return {};
        const auto& vertex = geometry.vertices[index];
        const auto morph = blendVertexMorph(*geometry.deformation, pose.morphWeights, index);
        glm::dmat4 matrixError(0.);
        const auto skin = vertexSkinMatrix(vertex, pose, &matrixError);
        if (!morph || !skin) return {};

        // 着色器先把 morph 写回单精度位置，再做蒙皮。拾取覆盖双精度结果和设备累积误差。
        const glm::dvec3 exact = glm::dvec3(vertex.position) + glm::dvec3(morph->position);
        const glm::dvec3 rounded{glm::vec3(exact)};
        if (!finite(rounded)) return {};
        PositionInterval input{glm::dvec4((glm::min)(exact, rounded), 1.), glm::dvec4((glm::max)(exact, rounded), 1.)};
        const auto position = transformPositionInterval(transformPositionInterval(input, *skin, matrixError),
            worldFromMesh, glm::dmat4(0.));
        if (!(position.min.w > 0.)) return {};
        glm::vec3 lo, hi;
        for (glm::length_t axis = 0; axis < 3; ++axis) {
            lo[axis] = outwardFloat((std::min)(position.min[axis] / position.min.w,
                position.min[axis] / position.max.w), false);
            hi[axis] = outwardFloat((std::max)(position.max[axis] / position.min.w,
                position.max[axis] / position.max.w), true);
        }
        bounds.encapsulate(lo);
        bounds.encapsulate(hi);
    }
    return bounds;
}

NAMESPACE_END
