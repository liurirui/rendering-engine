#include "MeshEditing.h"

#include <Assets/AssetManager.h>
#include <Assets/AssetTypes.h>
#include <Base/Logger.h>
#include <algorithm>

NAMESPACE_START

std::optional<MeshTarget> MeshTarget::capture(const Scene& scene, const Mesh& mesh) {
    for (const auto* node : scene.getMeshNodes())
        if (node->findMesh(mesh.slotId()) == &mesh) return capture(scene, *node, mesh);
    return std::nullopt;
}

MeshTarget MeshTarget::capture(const Scene& scene, const SceneNode& node, const Mesh& mesh) {
    MeshTarget result;
    if (scene.findNode(node.getId()) != &node || node.findMesh(mesh.slotId()) != &mesh) return result;
    result.sceneId_ = scene.getInstanceId();
    result.nodeId_ = node.getId();
    result.slot_ = mesh.slotId();
    result.primitiveId_ = mesh.primitiveId;
    result.materialSlot_ = mesh.materialSlot;
    result.source_ = mesh.source;
    return result;
}

Mesh* MeshTarget::resolve(Scene& scene) const {
    if (scene.getInstanceId() != sceneId_) return nullptr;
    const auto* node = scene.findNode(nodeId_);
    auto* mesh = node ? node->findMesh(slot_) : nullptr;
    if (!mesh || mesh->primitiveId != primitiveId_ || mesh->materialSlot != materialSlot_ ||
        !sameAssetVersion(source_, std::weak_ptr{mesh->source})) return nullptr;
    return mesh;
}

bool MeshTarget::sameTarget(const MeshTarget& other) const {
    return sceneId_ == other.sceneId_ && nodeId_ == other.nodeId_ && slot_ == other.slot_ &&
        primitiveId_ == other.primitiveId_ && materialSlot_ == other.materialSlot_ &&
        sameAssetVersion(source_, other.source_);
}

std::size_t meshUserCount(const Scene& scene, const Mesh& mesh) {
    const auto& asset = mesh.geometryAsset();
    if (!asset) return 0;
    std::size_t users = 0;
    for (const auto* node : scene.getMeshNodes()) {
        const auto& slots = node->getMeshes();
        if (std::any_of(slots.begin(), slots.end(), [&](const auto& slot) {
            return slot->geometryAsset() == asset;
        })) ++users;
    }
    return users;
}

namespace {
struct GeometrySlot {
    MeshTarget target;
    std::size_t lod;
    std::optional<MeshRange> range;
};

class GeometryCommand final : public EditCommand {
public:
    std::vector<GeometrySlot> slots;
    std::shared_ptr<const MeshAsset> before;
    std::shared_ptr<const MeshAsset> after;

    bool apply(Scene& scene) override { return transition(scene, *before, after); }
    bool revert(Scene& scene) override { return transition(scene, *after, before); }

private:
    bool transition(Scene& scene, const MeshAsset& expected, const std::shared_ptr<const MeshAsset>& next) {
        // 上传与发布之间仍可能撤场。先解析整批，防止后段失配时前段已被替换。
        std::vector<Mesh*> resolved;
        resolved.reserve(slots.size());
        for (const auto& slot : slots) {
            auto* mesh = slot.target.resolve(scene);
            if (!mesh || mesh->geometryAsset().get() != &expected ||
                mesh->lod() != slot.lod || mesh->range != slot.range || !next || !mesh->canUseGeometry(*next, slot.lod)) return false;
            resolved.push_back(mesh);
        }
        for (auto* mesh : resolved) mesh->publishGeometry(next);
        scene.notifyMeshEdit();
        return true;
    }
};
}

bool editMeshBasis(EditHistory& history, Scene& scene, AssetManager& assets, const Mesh& mesh,
    MeshEditScope scope, MeshBasisMode mode, std::optional<std::uint32_t> face) try {
    if (scope != MeshEditScope::Shared && scope != MeshEditScope::Instance) return false;
    auto command = std::make_unique<GeometryCommand>();
    command->before = mesh.geometryAsset();
    const auto& source = command->before;
    if (!source || !source->resource || !source->bvh) return false;
    bool found = false;
    for (const auto* node : scene.getMeshNodes()) {
        for (const auto& slot : node->getMeshes()) {
            if (slot.get() == &mesh) found = true;
            else if (scope == MeshEditScope::Instance || slot->geometryAsset() != source) continue;
            if (!slot->matchesGeometryRange()) return false;
            command->slots.push_back({MeshTarget::capture(scene, *node, *slot), slot->lod(), slot->range});
        }
    }
    if (!found) return false;

    const auto surface = mesh.range.value_or(MeshRange{0, static_cast<std::uint32_t>(source->indices.size())});
    command->after = assets.editMesh(*source, {{surface, face, mode}});
    if (!command->after) return false;
    return history.execute(scene, std::move(command));
} catch (const std::exception& error) {
    Logger::Error(std::string("Mesh edit failed. reason=") + error.what());
    return false;
}

namespace {
struct VisibilityChange {
    MeshTarget target;
    bool before;
    bool after;
};

class VisibilityCommand final : public EditCommand {
public:
    std::vector<VisibilityChange> changes;
    bool apply(Scene& scene) override { return transition(scene, true); }
    bool revert(Scene& scene) override { return transition(scene, false); }

private:
    bool transition(Scene& scene, bool forward) {
        for (const auto& change : changes) {
            const auto* mesh = change.target.resolve(scene);
            if (!mesh || mesh->visible != (forward ? change.before : change.after)) return false;
        }
        for (const auto& change : changes) {
            if (change.before != change.after)
                change.target.resolve(scene)->visible = forward ? change.after : change.before;
        }
        scene.notifyMeshEdit();
        return true;
    }
};

class LodCommand final : public EditCommand {
public:
    MeshTarget target;
    std::size_t before;
    std::size_t after;
    bool apply(Scene& scene) override { return transition(scene, before, after); }
    bool revert(Scene& scene) override { return transition(scene, after, before); }

private:
    bool transition(Scene& scene, std::size_t expected, std::size_t level) {
        auto* mesh = target.resolve(scene);
        if (!mesh || mesh->lod() != expected || !mesh->matchesGeometryRange() || !mesh->selectLod(level)) return false;
        scene.notifyMeshEdit();
        return true;
    }
};

class MaterialBindingCommand final : public EditCommand {
public:
    MeshTarget target;
    std::shared_ptr<MaterialAsset> before;
    std::shared_ptr<MaterialAsset> after;
    bool apply(Scene& scene) override { return transition(scene, before, after); }
    bool revert(Scene& scene) override { return transition(scene, after, before); }

private:
    bool transition(Scene& scene, const std::shared_ptr<MaterialAsset>& expected,
        const std::shared_ptr<MaterialAsset>& next) {
        auto* mesh = target.resolve(scene);
        if (!mesh || mesh->effectiveMaterialAsset() != expected) return false;
        // 实例属于目标槽。新基础材质与当前稀疏覆盖一起发布，旧帧仍引用原实例。
        std::shared_ptr<MaterialInstance> instance;
        if (mesh->hasMaterialOverrides()) {
            instance = std::make_shared<MaterialInstance>(next);
            instance->overrides = mesh->materialInstance()->overrides;
        }
        if (!mesh->publishMaterialBinding(next, std::move(instance))) return false;
        scene.notifyMeshEdit();
        return true;
    }
};
}

bool setMeshVisible(EditHistory& history, Scene& scene, const Mesh& mesh, bool visible) {
    if (mesh.visible == visible) return false;
    const auto target = MeshTarget::capture(scene, mesh);
    if (!target) return false;
    auto command = std::make_unique<VisibilityCommand>();
    command->changes.push_back({*target, mesh.visible, visible});
    return history.execute(scene, std::move(command));
}

bool isolateMesh(EditHistory& history, Scene& scene, const Mesh& mesh) {
    auto command = std::make_unique<VisibilityCommand>();
    bool found = false;
    bool changed = false;
    for (const auto* node : scene.getMeshNodes()) {
        for (const auto& slot : node->getMeshes()) {
            const bool selected = slot.get() == &mesh;
            found |= selected;
            changed |= selected != slot->visible;
            // 即使目标本来可见，重做隔离也必须确认它还在原槽。
            if (selected || slot->visible)
                command->changes.push_back({MeshTarget::capture(scene, *node, *slot), slot->visible, selected});
        }
    }
    return found && changed && history.execute(scene, std::move(command));
}

bool setMeshLod(EditHistory& history, Scene& scene, const Mesh& mesh, std::size_t level) {
    if (mesh.lod() == level || mesh.primitiveId.empty()) return false;
    const auto target = MeshTarget::capture(scene, mesh);
    if (!target) return false;
    auto command = std::make_unique<LodCommand>();
    command->target = *target;
    command->before = mesh.lod();
    command->after = level;
    return history.execute(scene, std::move(command));
}

bool setMeshMaterial(EditHistory& history, Scene& scene, const Mesh& mesh, std::shared_ptr<MaterialAsset> material) {
    const auto current = mesh.effectiveMaterialAsset();
    if (!current || !material || current == material) return false;
    const auto target = MeshTarget::capture(scene, mesh);
    if (!target) return false;
    for (const auto* node : scene.getMeshNodes()) {
        for (const auto& slot : node->getMeshes()) {
            if (slot->originalMaterialAsset() != material && slot->effectiveMaterialAsset() != material) continue;
            auto command = std::make_unique<MaterialBindingCommand>();
            command->target = *target;
            command->before = current;
            command->after = std::move(material);
            return history.execute(scene, std::move(command));
        }
    }
    return false;
}

NAMESPACE_END
