#include "MeshResource.h"

#include <Base/Logger.h>
#include <RHI/RenderContext.h>
#include <limits>

NAMESPACE_START

MeshResource::MeshResource(RenderContext& renderContext,
    const std::vector<Mesh::Vertex>& vertices,
    const std::vector<unsigned int>& indices,
    bool hasNormals,
    bool hasTexCoords,
    bool hasTangents)
    : renderContext_(renderContext), vertexCount_(vertices.size()), indexCount_(indices.size()) {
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
    desc.layout.strideBytes = sizeof(Mesh::Vertex);
    desc.layout.attributes.push_back({0, 3, offsetof(Mesh::Vertex, position)});
    if (hasNormals) {
        desc.layout.attributes.push_back({1, 3, offsetof(Mesh::Vertex, normal)});
    }
    if (hasTexCoords) {
        desc.layout.attributes.push_back({2, 2, offsetof(Mesh::Vertex, texCoords)});
    }
    if (hasTangents) {
        desc.layout.attributes.push_back({3, 3, offsetof(Mesh::Vertex, tangent)});
        desc.layout.attributes.push_back({4, 3, offsetof(Mesh::Vertex, bitangent)});
    }
    geometry_ = renderContext_.createGeometry(desc, vertices.data(), indices.data());
}

MeshResource::~MeshResource() = default;

void MeshResource::draw() const {
    if (geometry_) renderContext_.drawIndexed(*geometry_, 0, static_cast<std::uint32_t>(indexCount_));
}

NAMESPACE_END
