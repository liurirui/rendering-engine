#include "DeformationDraw.h"

#include "RenderItem.h"
#include <Assets/AssetTypes.h>
#include <RHI/RenderContext.h>
#include <RHI/Shader.h>
#include <Scene/MeshPose.h>
#include <algorithm>
#include <cmath>
#include <set>
#include <unordered_map>

NAMESPACE_START

std::optional<std::vector<SkinBatch>> splitSkinTriangles(const MeshAsset& asset, MeshRange range, std::size_t capacity) {
    if (!asset.deformation || !range.indexCount || !range.valid(asset.indices.size()) ||
        range.firstIndex % 3 || range.indexCount % 3) return {};
    std::vector<SkinBatch> result(1);
    std::set<std::uint16_t> palette;
    for (std::uint64_t i = range.firstIndex; i < std::uint64_t(range.firstIndex) + range.indexCount; i += 3) {
        std::set<std::uint16_t> used;
        for (std::uint64_t j = i; j < i + 3; ++j) {
            const auto source = asset.indices[j];
            if (source >= asset.vertices.size()) return {};
            const auto& vertex = asset.vertices[source];
            for (std::size_t influence = 0; influence < vertex.weights.size(); ++influence) {
                if (!vertex.weights[influence]) continue;
                const auto joint = vertex.joints[influence];
                if (joint >= asset.deformation->joints.size()) return {};
                used.insert(joint);
            }
        }
        if (used.size() > capacity) return {};
        const auto newJoints = std::count_if(used.begin(), used.end(), [&](auto id) { return !palette.count(id); });
        if (palette.size() + newJoints > capacity) {
            result.back().sourceJoints.assign(palette.begin(), palette.end());
            result.emplace_back();
            palette.clear();
        }
        palette.insert(used.begin(), used.end());
        result.back().sourceFaces.push_back(static_cast<std::uint32_t>(i / 3));
    }
    result.back().sourceJoints.assign(palette.begin(), palette.end());
    return result;
}

namespace {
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

std::optional<DeformationBatch> uploadBatch(RenderContext& context, const MeshDeformationFrame& frame,
    const SkinBatch& batch, bool morph, const MeshPose* previous, bool& usableHistory) {
    const auto& source = *frame.geometry;
    const auto& pose = *frame.pose;
    std::vector<DrawVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::unordered_map<std::uint32_t, std::uint32_t> remappedVertices;
    indices.reserve(batch.sourceFaces.size() * 3);
    for (const auto face : batch.sourceFaces) {
        for (std::size_t j = std::size_t(face) * 3; j < std::size_t(face) * 3 + 3; ++j) {
            const auto vertexIndex = source.indices[j];
            const auto [entry, inserted] = remappedVertices.try_emplace(vertexIndex, static_cast<std::uint32_t>(vertices.size()));
            indices.push_back(entry->second);
            if (!inserted) continue;
            DrawVertex vertex{source.vertices[vertexIndex], {}};
            for (std::size_t i = 0; i < vertex.base.joints.size(); ++i) {
                const auto joint = vertex.base.joints[i];
                const auto mapped = std::lower_bound(batch.sourceJoints.begin(), batch.sourceJoints.end(), joint);
                vertex.base.joints[i] = vertex.base.weights[i] ? static_cast<std::uint16_t>(mapped - batch.sourceJoints.begin()) : 0;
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
        // 为当前和历史姿态各预留一组 std140 mat4。
        draw->jointCapacity = (std::min)(std::size_t(128), context.maxUniformBlockBytes() / (2 * sizeof(glm::mat4)));
        if (!draw->jointCapacity) return {};
    }
    draw->morph = !pose.morphWeights.empty();
    if (pose.joints.size() <= draw->jointCapacity && !draw->morph) {
        draw->batches.push_back({{}, pose.joints, earlier ? earlier->joints : std::vector<glm::mat4>{}, {}, range});
        return draw;
    }
    const auto batches = splitSkinTriangles(source, range, draw->jointCapacity);
    if (!batches) return {};
    draw->batches.reserve(batches->size());
    for (const auto& batch : *batches) {
        auto prepared = uploadBatch(context, frame, batch, draw->morph, earlier, draw->hasPreviousPose);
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
        for (std::size_t i = 0; i < batch.joints.size(); ++i)
            shader.setMat4(("skinJoints[" + std::to_string(i) + "]").c_str(), batch.joints[i]);
        if (velocity) {
            for (std::size_t i = 0; i < batch.previousJoints.size(); ++i)
                shader.setMat4(("previousSkinJoints[" + std::to_string(i) + "]").c_str(), batch.previousJoints[i]);
        }
        const auto* geometry = batch.geometry ? batch.geometry.get() : item.meshResource->geometry();
        if (geometry) context.drawIndexed(*geometry, batch.range.firstIndex, batch.range.indexCount);
    }
}

NAMESPACE_END
