#include "Geometry.h"
#include <limits>

NAMESPACE_START

bool validVertexLayout(const VertexLayout& layout) {
    const auto stride = layout.strideBytes;
    if (!stride || layout.attributes.empty()) return false;
    for (auto it = layout.attributes.begin(); it != layout.attributes.end(); ++it) {
        for (auto prior = layout.attributes.begin(); prior != it; ++prior)
            if (prior->location == it->location) return false;
        std::size_t bytes = 0;
        switch (it->format) {
        case VertexFormat::Float32:
            if (!it->components || it->components > 4) return false;
            bytes = sizeof(float);
            break;
        case VertexFormat::UInt16:
        case VertexFormat::UNorm8:
            if (it->components != 4) return false;
            bytes = it->format == VertexFormat::UInt16 ? 2 : 1;
            break;
        default:
            return false;
        }
        if (stride % bytes || it->offsetBytes % bytes || it->offsetBytes > stride ||
            it->components * bytes > stride - it->offsetBytes) return false;
    }
    return true;
}

bool validVertexPatches(const GeometryDesc& source, const VertexLayout& layout,
    const std::vector<VertexPatch>& patches) {
    const auto stride = layout.strideBytes;
    if (patches.empty() || stride != source.layout.strideBytes || stride % 4 || !validVertexLayout(layout) ||
        source.vertexCount > (std::numeric_limits<std::size_t>::max)() / stride) return false;

    std::uint32_t end = 0;
    for (const auto& patch : patches) {
        if (!patch.data || !patch.vertexCount || patch.firstVertex > source.vertexCount ||
            patch.vertexCount > source.vertexCount - patch.firstVertex ||
            (end && patch.firstVertex <= end)) return false;
        end = patch.firstVertex + patch.vertexCount;
    }
    return true;
}

NAMESPACE_END
