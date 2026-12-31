#include "Mesh.h"

#include <Assets/AssetTypes.h>

NAMESPACE_START

bool Mesh::publishMaterialBinding(std::shared_ptr<MaterialAsset> asset, std::shared_ptr<MaterialInstance> instance) {
    if (!asset && instance) asset = instance->baseMaterial;
    if (instance && instance->baseMaterial != asset) return false;
    const auto original = originalMaterialAsset();
    originalMaterial_ = original == asset ? nullptr : original;
    materialAsset_ = std::move(asset);
    materialInstance_ = std::move(instance);
    ++materialBindingRevision_;
    return true;
}

bool Mesh::publishSourceMaterial(std::shared_ptr<MaterialAsset> asset, std::shared_ptr<MaterialInstance> instance) {
    if (!publishMaterialBinding(std::move(asset), std::move(instance))) return false;
    originalMaterial_.reset();
    return true;
}

bool Mesh::publishMaterialInstance(std::shared_ptr<MaterialInstance> instance) {
    if (instance && instance->baseMaterial != materialAsset_) return false;
    materialInstance_ = std::move(instance);
    return true;
}

const MeshResource* Mesh::gpuResource() const {
    const auto& geometry = geometryAsset();
    return geometry ? geometry->resource.get() : nullptr;
}

bool Mesh::hasSkinBinding() const {
    const auto& geometry = geometryAsset();
    return modelAttachment_ && geometry && geometry->hasSkin && geometry->deformation &&
        !geometry->deformation->joints.empty();
}

const MeshPrimitive* Mesh::matchedPrimitive() const {
    const auto& geometry = geometryAsset();
    if (!geometry || primitiveId.empty() || (range && !range->valid(geometry->indices.size()))) return nullptr;
    const auto* part = geometry->primitive(primitiveId);
    if (!part || part->materialSlot != materialSlot || lod_ >= part->levels.size()) return nullptr;
    return range == part->levels[lod_].range ? part : nullptr;
}

bool Mesh::matchesGeometryRange() const {
    if (!primitiveId.empty()) return matchedPrimitive() != nullptr;
    const auto& geometry = geometryAsset();
    return geometry && lod_ == 0 && geometry->primitives.empty() && (!range || range->valid(geometry->indices.size()));
}

namespace {
struct GeometrySelection {
    std::optional<MeshRange> range;
    Bounds bounds;
};

// 在写入槽前解析完整结果。手工指定的索引段没有独立 LOD，沿用调用方提供的包围盒。
std::optional<GeometrySelection> resolveGeometry(const Mesh& mesh, const MeshAsset& geometry, std::size_t level) {
    if (mesh.primitiveId.empty()) {
        if (level || !geometry.primitives.empty()) return {};
        if (mesh.range && !mesh.range->valid(geometry.indices.size())) return {};
        return GeometrySelection{mesh.range, mesh.range ? mesh.localBounds : geometry.localBounds};
    }
    const auto* part = geometry.primitive(mesh.primitiveId);
    if (!part || part->materialSlot != mesh.materialSlot || level >= part->levels.size()) return {};
    const auto& selected = part->levels[level];
    if (!geometry.resource || !selected.range.valid(geometry.resource->indexCount()) ||
        !selected.range.valid(geometry.indices.size())) return {};
    return GeometrySelection{selected.range, selected.bounds};
}
}

bool Mesh::canUseGeometry(const MeshAsset& geometry, std::size_t level) const {
    return resolveGeometry(*this, geometry, level).has_value();
}

bool Mesh::publishGeometry(const std::shared_ptr<const MeshAsset>& version, std::size_t level) {
    if (!version) return false;
    const auto next = resolveGeometry(*this, *version, level);
    if (!next) return false;
    editedGeometry_ = version == source ? nullptr : version;
    lod_ = level;
    range = next->range;
    localBounds = next->bounds;
    ++geometryRevision;
    return true;
}

bool Mesh::selectLod(std::size_t level) {
    const auto& geometry = geometryAsset();
    if (!geometry || !geometry->resource) return false;
    if (primitiveId.empty()) return level == 0 && !range;
    const auto next = resolveGeometry(*this, *geometry, level);
    if (!next) return false;
    lod_ = level;
    range = next->range;
    localBounds = next->bounds;
    return true;
}

NAMESPACE_END
