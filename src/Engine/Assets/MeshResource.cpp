#include "MeshResource.h"

#include <Base/Logger.h>
#include <RHI/RenderContext.h>
#include <limits>
#include <cmath>

NAMESPACE_START

MeshResource::MeshResource(RenderContext& renderContext,
    const std::vector<MeshVertex>& vertices,
    const std::vector<unsigned int>& indices,
    bool hasNormals,
    bool hasTexCoords,
    bool hasTangents, bool hasTexCoords1, IndexType indexType, bool hasSkin)
    : vertexCount_(vertices.size()), indexCount_(indices.size()), indexType_(indexType),
      uv0_(hasTexCoords), uv1_(hasTexCoords1) {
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

    GeometryDesc desc;
    desc.indexType = indexType;
    desc.vertexCount = static_cast<std::uint32_t>(vertices.size());
    desc.indexCount = static_cast<std::uint32_t>(indices.size());
    desc.layout.strideBytes = sizeof(MeshVertex);
    desc.layout.attributes.push_back({0, 3, offsetof(MeshVertex, position)});
    if (hasNormals) {
        desc.layout.attributes.push_back({1, 3, offsetof(MeshVertex, normal)});
    }
    if (hasTexCoords) {
        desc.layout.attributes.push_back({2, 2, offsetof(MeshVertex, texCoords)});
    }
    if (hasTangents) {
        desc.layout.attributes.push_back({3, 3, offsetof(MeshVertex, tangent)});
        desc.layout.attributes.push_back({4, 3, offsetof(MeshVertex, bitangent)});
    }
    if (hasTexCoords1) {
        desc.layout.attributes.push_back({5, 2, offsetof(MeshVertex, texCoords1)});
    }
    if (hasSkin) {
        desc.layout.attributes.push_back({6, 4, offsetof(MeshVertex, joints), VertexFormat::UInt16});
        desc.layout.attributes.push_back({7, 4, offsetof(MeshVertex, weights), VertexFormat::UNorm8});
    }
    layout_ = desc.layout;
    const void* data = compact.empty() ? static_cast<const void*>(indices.data()) : compact.data();
    geometry_ = renderContext.createGeometry(desc, vertices.data(), data);
}

MeshResource::~MeshResource() = default;

NAMESPACE_END
