#include "MeshResource.h"

#include <Base/Logger.h>
#include <RHI/RenderContext.h>
#include <limits>

NAMESPACE_START

MeshResource::MeshResource(RenderContext& renderContext,
    const std::vector<MeshVertex>& vertices,
    const std::vector<unsigned int>& indices,
    bool hasNormals,
    bool hasTexCoords,
    bool hasTangents, bool hasTexCoords1)
    : vertexCount_(vertices.size()), indexCount_(indices.size()), uv0_(hasTexCoords), uv1_(hasTexCoords1) {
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
    GeometryDesc desc;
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
    geometry_ = renderContext.createGeometry(desc, vertices.data(), indices.data());
}

MeshResource::~MeshResource() = default;

NAMESPACE_END
