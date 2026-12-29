#include "DeformationDraw.h"

#include "RenderItem.h"
#include <Assets/AssetTypes.h>
#include <RHI/RenderContext.h>
#include <RHI/Shader.h>
#include <Scene/MeshPose.h>
#include <algorithm>
#include <cmath>
#include <string_view>

NAMESPACE_START

std::optional<std::vector<SkinBatch>> splitSkinTriangles(const MeshAsset& asset, MeshRange range, std::size_t capacity) {
    if (!asset.deformation || !range.indexCount || !range.valid(asset.indices.size()) ||
        range.firstIndex % 3 || range.indexCount % 3) return {};
    std::vector<SkinBatch> result(1);
    // 按关节编号直接查重。保留三角形顺序，仅在一个批次完成后排序供上传重映射使用。
    std::vector<unsigned char> included(asset.deformation->joints.size());
    const auto end = std::uint64_t(range.firstIndex) + range.indexCount;
    for (std::uint64_t i = range.firstIndex; i < end;) {
        auto& palette = result.back().sourceJoints;
        const auto beforeFace = palette.size();
        for (std::uint64_t j = i; j < i + 3; ++j) {
            const auto source = asset.indices[j];
            if (source >= asset.vertices.size()) return {};
            const auto& vertex = asset.vertices[source];
            for (std::size_t influence = 0; influence < vertex.weights.size(); ++influence) {
                if (!vertex.weights[influence]) continue;
                const auto joint = vertex.joints[influence];
                if (joint >= included.size()) return {};
                if (!included[joint]) {
                    included[joint] = 1;
                    palette.push_back(joint);
                }
            }
        }
        if (palette.size() > capacity) {
            // 当前面留给新批次重试。空批次也装不下时，单个三角形已经超出设备容量。
            if (result.back().sourceFaces.empty()) return {};
            for (const auto joint : palette) included[joint] = 0;
            palette.resize(beforeFace);
            result.emplace_back();
            continue;
        }
        result.back().sourceFaces.push_back(static_cast<std::uint32_t>(i / 3));
        i += 3;
    }
    for (auto& batch : result) std::sort(batch.sourceJoints.begin(), batch.sourceJoints.end());
    return result;
}

namespace {
// 速度阶段要同时容纳两帧。使用固定档位，避免为每个模型编译一个变体。
std::size_t jointCapacity(std::size_t joints, std::size_t blockBytes) {
    const auto limit = blockBytes / (2 * sizeof(glm::mat4));
    for (std::size_t capacity : {32, 128, 256})
        if (joints <= capacity) return (std::min)(capacity, limit);
    return (std::min)(std::size_t(256), limit);
}

bool hasActiveMorph(const MeshPose& pose) {
    return std::any_of(pose.morphWeights.begin(), pose.morphWeights.end(), [](float w) { return w != 0.f; });
}

void writeJointMatrices(const Shader& shader, const char* name, const std::vector<glm::mat4>& matrices) {
    if (matrices.empty() || shader.setMat4Array(name, matrices.data(), static_cast<std::uint32_t>(matrices.size()))) return;
    // 不支持连续写入的布局仍按原成员名逐项提交。
    const std::string_view firstElement(name);
    const std::string prefix(firstElement.substr(0, firstElement.find('[')));
    for (std::size_t i = 0; i < matrices.size(); ++i)
        shader.setMat4((prefix + "[" + std::to_string(i) + "]").c_str(), matrices[i]);
}

struct DrawVertex {
    MeshVertex base;
    VertexMorphDelta morph;
    glm::vec3 previousMorphPosition{0.f};
};

bool finiteJointMatrix(const glm::mat4& matrix) {
    for (glm::length_t column = 0; column < 4; ++column)
        for (glm::length_t row = 0; row < 4; ++row)
            if (!std::isfinite(matrix[column][row])) return false;
    return true;
}

// splitSkinTriangles 已验证源顶点下标。用批次标记复用同一张表，拆批后同一个顶点可能有不同的局部关节号。
struct VertexMapping {
    const SkinBatch* batch = nullptr;
    std::uint32_t index = 0;
};

std::optional<DeformationBatch> uploadBatch(RenderContext& context, const MeshDeformationFrame& frame,
    const SkinBatch& batch, std::vector<VertexMapping>& vertexMap, bool morph, const MeshPose* previous, bool& usableHistory) {
    const auto& source = *frame.geometry;
    const auto& pose = *frame.pose;
    std::vector<DrawVertex> vertices;
    std::vector<std::uint32_t> indices;
    indices.reserve(batch.sourceFaces.size() * 3);
    vertices.reserve((std::min)(source.vertices.size(), batch.sourceFaces.size() * 3));
    for (const auto face : batch.sourceFaces) {
        for (std::size_t j = std::size_t(face) * 3; j < std::size_t(face) * 3 + 3; ++j) {
            const auto vertexIndex = source.indices[j];
            auto& mappedVertex = vertexMap[vertexIndex];
            if (mappedVertex.batch == &batch) {
                indices.push_back(mappedVertex.index);
                continue;
            }
            mappedVertex = {&batch, static_cast<std::uint32_t>(vertices.size())};
            indices.push_back(mappedVertex.index);
            DrawVertex vertex{source.vertices[vertexIndex], {}};
            for (std::size_t i = 0; i < vertex.base.joints.size(); ++i) {
                const auto joint = vertex.base.joints[i];
                if (!vertex.base.weights[i]) {
                    vertex.base.joints[i] = 0;
                    continue;
                }
                const auto mapped = std::lower_bound(batch.sourceJoints.begin(), batch.sourceJoints.end(), joint);
                vertex.base.joints[i] = static_cast<std::uint16_t>(mapped - batch.sourceJoints.begin());
            }
            if (morph) {
                const auto delta = blendVertexMorph(*source.deformation, pose.morphWeights, vertexIndex);
                if (!delta) return {};
                vertex.morph = *delta;
                if (usableHistory) {
                    const auto earlier = blendVertexMorph(*source.deformation, previous->morphWeights, vertexIndex);
                    usableHistory = bool(earlier);
                    if (earlier) vertex.previousMorphPosition = earlier->position;
                }
            }
            vertices.push_back(vertex);
        }
    }
    auto layout = source.resource->layout();
    layout.strideBytes = sizeof(DrawVertex);
    if (morph) {
        constexpr auto base = offsetof(DrawVertex, morph);
        layout.attributes.push_back({8, 3, base + offsetof(VertexMorphDelta, position)});
        layout.attributes.push_back({9, 3, base + offsetof(VertexMorphDelta, normal)});
        layout.attributes.push_back({10, 3, base + offsetof(VertexMorphDelta, tangent)});
        layout.attributes.push_back({11, 3, offsetof(DrawVertex, previousMorphPosition)});
    }
    const auto count = static_cast<std::uint32_t>(indices.size());
    auto gpu = context.createGeometry({std::move(layout), static_cast<std::uint32_t>(vertices.size()), count, IndexType::UInt32},
        vertices.data(), indices.data());
    if (!gpu) return {};
    DeformationBatch result;
    result.geometry = std::move(gpu);
    result.range = {0, count};
    result.sourceFaces = batch.sourceFaces;
    result.joints.reserve(batch.sourceJoints.size());
    for (const auto joint : batch.sourceJoints) result.joints.push_back(pose.joints[joint]);
    if (previous) {
        result.previousJoints.reserve(batch.sourceJoints.size());
        for (const auto joint : batch.sourceJoints) result.previousJoints.push_back(previous->joints[joint]);
    }
    return result;
}
}

std::shared_ptr<const DeformationDraw> prepareDeformationDraw(RenderContext& context,
    const MeshDeformationFrame& frame, MeshRange range, const MeshDeformationFrame* previous) {
    if (!frame.geometry || !frame.geometry->resource || !frame.geometry->deformation || !frame.pose) return {};
    const auto& source = *frame.geometry;
    const auto& pose = *frame.pose;
    if (pose.joints.size() != source.deformation->joints.size() ||
        pose.morphWeights.size() != source.deformation->morphTargets.size()) return {};
    const MeshPose* earlier = nullptr;
    if (previous && previous->geometry == frame.geometry && previous->pose &&
        previous->pose->joints.size() == pose.joints.size() && previous->pose->morphWeights.size() == pose.morphWeights.size() &&
        std::all_of(previous->pose->joints.begin(), previous->pose->joints.end(), finiteJointMatrix) &&
        std::all_of(previous->pose->morphWeights.begin(), previous->pose->morphWeights.end(), [](float weight) {
            return std::isfinite(weight);
        }))
        earlier = &*previous->pose;
    auto draw = std::make_shared<DeformationDraw>();
    draw->hasPreviousPose = earlier != nullptr;
    if (!pose.joints.empty()) {
        draw->jointCapacity = jointCapacity(pose.joints.size(), context.maxUniformBlockBytes());
        if (!draw->jointCapacity) return {};
    }
    // 表情回到零的第一帧仍要为速度阶段提供上一帧的顶点增量。
    draw->morph = hasActiveMorph(pose) || (earlier && hasActiveMorph(*earlier));
    if (pose.joints.size() <= draw->jointCapacity && !draw->morph) {
        draw->batches.push_back({{}, pose.joints, earlier ? earlier->joints : std::vector<glm::mat4>{}, {}, range});
        return draw;
    }
    const auto batches = splitSkinTriangles(source, range, draw->jointCapacity);
    if (!batches) return {};
    std::vector<VertexMapping> vertexMap(source.vertices.size());
    draw->batches.reserve(batches->size());
    for (const auto& batch : *batches) {
        auto prepared = uploadBatch(context, frame, batch, vertexMap, draw->morph, earlier, draw->hasPreviousPose);
        if (!prepared) return {};
        draw->batches.push_back(std::move(*prepared));
    }
    return draw;
}

Bounds deformationBounds(const MeshDeformationFrame& frame, Bounds localBounds) {
    if (!frame.geometry || !frame.geometry->deformation || !frame.pose || !localBounds.isValid()) return {};
    const auto& shape = *frame.geometry->deformation;
    const auto& pose = *frame.pose;
    if (pose.morphWeights.size() != shape.morphTargets.size()) return {};
    for (std::size_t i = 0; i < pose.morphWeights.size(); ++i) {
        const auto weight = pose.morphWeights[i];
        if (weight == 0.f || shape.morphTargets[i].positionDeltas.empty()) continue;
        Bounds delta;
        for (const auto& position : shape.morphTargets[i].positionDeltas) delta.encapsulate(weight * position);
        localBounds.min += delta.min;
        localBounds.max += delta.max;
    }
    // 非负归一化权重只会把顶点放在各关节结果的凸包内。另保留零权重顶点的原路径。
    Bounds expanded = localBounds;
    for (const auto& joint : pose.joints) {
        const auto moved = localBounds.transformed(joint);
        expanded.encapsulate(moved.min);
        expanded.encapsulate(moved.max);
    }
    return expanded;
}

void useDeformationDefines(ShaderHandle& handle, const DeformationDraw& draw) {
    if (draw.jointCapacity) handle.defines.push_back("ENGINE_SKIN_JOINTS " + std::to_string(draw.jointCapacity));
    if (draw.morph) handle.defines.emplace_back("ENGINE_MORPH");
}

void drawRenderItem(RenderContext& context, const Shader& shader, const RenderItem& item, bool velocity) {
    if (!item.deformation) {
        if (const auto* geometry = item.meshResource->geometry())
            context.drawIndexed(*geometry, item.range.firstIndex, item.range.indexCount);
        return;
    }
    for (const auto& batch : item.deformation->batches) {
        writeJointMatrices(shader, "skinJoints[0]", batch.joints);
        if (velocity) writeJointMatrices(shader, "previousSkinJoints[0]", batch.previousJoints);
        const auto* geometry = batch.geometry ? batch.geometry.get() : item.meshResource->geometry();
        if (geometry) context.drawIndexed(*geometry, batch.range.firstIndex, batch.range.indexCount);
    }
}

NAMESPACE_END
