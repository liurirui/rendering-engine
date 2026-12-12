#include "MeshResource.h"
#include "AssetTypes.h"

#include <Base/Logger.h>
#include <RHI/RenderContext.h>
#include <limits>
#include <cmath>

NAMESPACE_START

namespace {
VertexLayout meshLayout(bool normals, bool uv0, bool tangents, bool uv1, bool skin) {
    VertexLayout layout;
    layout.strideBytes = sizeof(MeshVertex);
    layout.attributes.push_back({0, 3, offsetof(MeshVertex, position)});
    if (normals) layout.attributes.push_back({1, 3, offsetof(MeshVertex, normal)});
    if (uv0) layout.attributes.push_back({2, 2, offsetof(MeshVertex, texCoords)});
    if (tangents) {
        layout.attributes.push_back({3, 3, offsetof(MeshVertex, tangent)});
        layout.attributes.push_back({4, 3, offsetof(MeshVertex, bitangent)});
    }
    if (uv1) layout.attributes.push_back({5, 2, offsetof(MeshVertex, texCoords1)});
    if (skin) {
        layout.attributes.push_back({6, 4, offsetof(MeshVertex, joints), VertexFormat::UInt16});
        layout.attributes.push_back({7, 4, offsetof(MeshVertex, weights), VertexFormat::UNorm8});
    }
    return layout;
}
}

MeshResource::MeshResource(RenderContext& renderContext,
    const std::vector<MeshVertex>& vertices,
    const std::vector<unsigned int>& indices,
    bool hasNormals,
    bool hasTexCoords,
    bool hasTangents, bool hasTexCoords1, IndexType indexType, bool hasSkin)
    : context_(renderContext), vertexCount_(vertices.size()), indexCount_(indices.size()), indexType_(indexType),
      uv0_(hasTexCoords), uv1_(hasTexCoords1), normals_(hasNormals), tangents_(hasTangents), skin_(hasSkin) {
    if (vertices.empty() || indices.empty()) {
        Logger::Error("MeshResource creation rejected empty geometry. vertices=" +
            std::to_string(vertices.size()) + ", indices=" + std::to_string(indices.size()));
        return;
    }
    if (vertices.size() > (std::numeric_limits<std::uint32_t>::max)() ||
        indices.size() > (std::numeric_limits<std::uint32_t>::max)()) {
        Logger::Error("MeshResource geometry exceeds the RHI draw count limit.");
        return;
    }

    static_assert(sizeof(unsigned int) == sizeof(std::uint32_t), "Mesh indices must match their RHI type.");
    if (indices.size() % 3 != 0 || (indexType != IndexType::UInt16 && indexType != IndexType::UInt32)) {
        Logger::Error("Invalid triangle index format or count.");
        return;
    }
    for (const auto& vertex : vertices) {
        const auto& p = vertex.position;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
            Logger::Error("Non-finite mesh position.");
            return;
        }
    }
    // CPU 端始终保留原始 32 位索引。检查后再压缩，不能让截断后的索引指向其他顶点。
    std::vector<std::uint16_t> compact;
    if (indexType == IndexType::UInt16) compact.reserve(indices.size());
    for (const auto index : indices) {
        if (index >= vertices.size() || (indexType == IndexType::UInt16 &&
            index > (std::numeric_limits<std::uint16_t>::max)())) {
            Logger::Error("Mesh index outside vertex buffer or index format.");
            return;
        }
        if (indexType == IndexType::UInt16) compact.push_back(static_cast<std::uint16_t>(index));
    }

    layout_ = meshLayout(normals_, uv0_, tangents_, uv1_, skin_);
    const GeometryDesc desc{layout_, static_cast<std::uint32_t>(vertexCount_),
        static_cast<std::uint32_t>(indexCount_), indexType_};
    const void* data = compact.empty() ? static_cast<const void*>(indices.data()) : compact.data();
    geometry_ = renderContext.createGeometry(desc, vertices.data(), data);
}

bool MeshResource::matches(const RenderContext& context, const MeshAsset& source) const {
    return &context_ == &context && isValid() && vertexCount_ == source.vertices.size() &&
        indexCount_ == source.indices.size() && indexType_ == source.indexType &&
        uv0_ == source.hasTexCoords && uv1_ == source.hasTexCoords1 && skin_ == source.hasSkin &&
        normals_ == source.hasNormals && tangents_ == source.hasTangents;
}

MeshResource::MeshResource(const MeshResource& source, bool hasNormals, bool hasTangents,
    const std::vector<VertexPatch>& patches)
    : context_(source.context_), vertexCount_(source.vertexCount_), indexCount_(source.indexCount_),
      indexType_(source.indexType_), uv0_(source.uv0_), uv1_(source.uv1_), normals_(hasNormals),
      tangents_(hasTangents), skin_(source.skin_) {
    layout_ = meshLayout(normals_, uv0_, tangents_, uv1_, skin_);
    geometry_ = context_.cloneGeometry(*source.geometry_, layout_, patches);
}

MeshResource::~MeshResource() = default;

NAMESPACE_END
