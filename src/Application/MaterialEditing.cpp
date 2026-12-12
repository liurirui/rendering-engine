#include "MaterialEditing.h"
#include <Assets/AssetTypes.h>
#include <algorithm>
#include <set>
#include <cmath>

NAMESPACE_START

namespace {
std::string materialKey(const Mesh& mesh) {
    if (!mesh.source || mesh.source->material != mesh.effectiveMaterialAsset()) return {};
    return mesh.source->materialKey;
}
}

std::optional<MaterialTarget> MaterialTarget::capture(const Scene& scene, const Mesh& mesh, MaterialScope scope) {
    if (!mesh.effectiveMaterialAsset() || (scope != MaterialScope::Instance && scope != MaterialScope::Shared))
        return std::nullopt;
    for (const auto* node : scene.getMeshNodes()) {
        const auto& slots = node->getMeshes();
        for (std::size_t i = 0; i < slots.size(); ++i) {
            if (slots[i].get() != &mesh) continue;
            MaterialTarget result;
            result.sceneId_ = scene.getInstanceId();
            result.nodeId_ = node->getId();
            result.slot_ = i;
            result.asset_ = mesh.effectiveMaterialAsset();
            result.assetKey_ = materialKey(mesh);
            result.scope_ = scope;
            return result;
        }
    }
    return std::nullopt;
}

bool MaterialTarget::sameTarget(const MaterialTarget& other) const {
    return sceneId_ == other.sceneId_ && nodeId_ == other.nodeId_ && slot_ == other.slot_ &&
        scope_ == other.scope_ && assetKey_ == other.assetKey_ &&
        !asset_.owner_before(other.asset_) && !other.asset_.owner_before(asset_);
}

Mesh* MaterialTarget::resolve(Scene& scene) const {
    if (scene.getInstanceId() != sceneId_) return nullptr;
    const auto* node = scene.findNode(nodeId_);
    if (!node || slot_ >= node->getMeshes().size()) return nullptr;
    auto* mesh = node->getMeshes()[slot_].get();
    const auto asset = mesh->effectiveMaterialAsset();
    if (!asset || asset_.lock() != asset || materialKey(*mesh) != assetKey_) return nullptr;
    return mesh;
}

std::vector<SceneNode::Id> MaterialTarget::affectedNodes(Scene& scene) const {
    const auto* mesh = resolve(scene);
    if (!mesh) return {};
    if (scope_ == MaterialScope::Instance) return {nodeId_};
    const auto asset = mesh->effectiveMaterialAsset();
    std::vector<SceneNode::Id> nodes;
    for (const auto* node : scene.getMeshNodes()) {
        const auto& slots = node->getMeshes();
        if (std::any_of(slots.begin(), slots.end(), [&](const auto& slot) {
            return slot->effectiveMaterialAsset() == asset;
        })) nodes.push_back(node->getId());
    }
    return nodes;
}

bool sameMaterialValue(const MaterialValue& a, const MaterialValue& b) {
    if (a.index() != b.index()) return false;
    const auto equal = [](float x, float y) { return x == y || (std::isnan(x) && std::isnan(y)); };
    if (const auto* x = std::get_if<float>(&a)) return equal(*x, std::get<float>(b));
    if (const auto* x = std::get_if<glm::vec3>(&a)) {
        const auto& y = std::get<glm::vec3>(b);
        return equal(x->r, y.r) && equal(x->g, y.g) && equal(x->b, y.b);
    }
    if (const auto* x = std::get_if<MaterialUV>(&a)) {
        const auto& y = std::get<MaterialUV>(b);
        return x->set == y.set && equal(x->rotation, y.rotation) &&
            equal(x->offset.x, y.offset.x) && equal(x->offset.y, y.offset.y) &&
            equal(x->scale.x, y.scale.x) && equal(x->scale.y, y.scale.y);
    }
    return a == b;
}

namespace {
// 不允许共享编辑把没有该坐标集的继承对象指向缺失属性。
bool supportsUV(Scene& scene, const MaterialTarget& target, const Mesh& mesh, std::string_view id, unsigned set) {
    if (!mesh.resource || !mesh.resource->hasUV(set)) return false;
    if (target.scope() == MaterialScope::Instance) return true;
    const auto asset = mesh.effectiveMaterialAsset();
    for (const auto* node : scene.getMeshNodes()) {
        for (const auto& slot : node->getMeshes()) {
            if (slot->effectiveMaterialAsset() != asset) continue;
            if (slot->materialInstance && slot->materialInstance->overrides.find(id)) continue;
            if (!slot->resource || !slot->resource->hasUV(set)) return false;
        }
    }
    return true;
}

struct MaterialPatch {
    std::vector<std::string_view> ids;
    MaterialOverrides before;
    MaterialOverrides after;
};

bool matches(const Mesh& mesh, MaterialScope scope, const MaterialParameter& parameter, const MaterialOverrides& state) {
    const auto* expected = state.find(parameter.id);
    if (scope == MaterialScope::Shared) return expected && sameMaterialValue(parameter.read(mesh.effectiveMaterialAsset()->material), *expected);
    const auto* actual = mesh.materialInstance ? mesh.materialInstance->overrides.find(parameter.id) : nullptr;
    return actual && expected ? sameMaterialValue(*actual, *expected) : actual == expected;
}

class MaterialCommand final : public EditCommand {
public:
    MaterialCommand(const MaterialTarget& target, MaterialPatch patch, bool continuation)
        : target_(target), patch_(std::move(patch)), continuation_(continuation) {}

    bool apply(Scene& scene) override { return transition(scene, patch_.before, patch_.after, true); }
    bool revert(Scene& scene) override { return transition(scene, patch_.after, patch_.before, false); }

    bool absorb(EditCommand& next) noexcept override {
        auto* edit = dynamic_cast<MaterialCommand*>(&next);
        if (!edit || !edit->continuation_ || !target_.sameTarget(edit->target_) ||
            patch_.ids.size() != 1 || patch_.ids != edit->patch_.ids) return false;
        const auto id = patch_.ids.front();
        const auto* last = patch_.after.find(id);
        const auto* before = edit->patch_.before.find(id);
        if (!last || !before || !sameMaterialValue(*last, *before) || !edit->patch_.after.find(id)) return false;
        patch_.after = std::move(edit->patch_.after);
        return true;
    }

private:
    bool transition(Scene& scene, const MaterialOverrides& expected, const MaterialOverrides& replacement, bool forward) {
        auto* mesh = target_.resolve(scene);
        if (!mesh) return false;
        for (auto id : patch_.ids) {
            const auto& parameter = *materialParameter(id);
            if (!matches(*mesh, target_.scope(), parameter, expected)) return false;
            // 恢复旧状态和删除覆盖不应被新挂接的网格阻塞。队列会诊断缺失属性。
            if (forward) {
                const auto* value = replacement.find(id);
                const auto* uv = value ? std::get_if<MaterialUV>(value) : nullptr;
                if (uv && *uv != MaterialUV{} && !supportsUV(scene, target_, *mesh, id, uv->set)) return false;
            }
        }

        if (target_.scope() == MaterialScope::Shared) {
            replacement.applyTo(mesh->effectiveMaterialAsset()->material);
        } else {
            // 先构造完整候选，分配失败时保留原实例；其他参数可能已由独立操作更新。
            MaterialOverrides next;
            if (mesh->materialInstance) next = mesh->materialInstance->overrides;
            for (auto id : patch_.ids) next.copyFrom(id, replacement);
            if (next.empty()) mesh->resetMaterialInstance();
            else mesh->publishMaterialOverrides(std::move(next));
        }
        return true;
    }

    MaterialTarget target_;
    MaterialPatch patch_;
    bool continuation_;
};
}

bool editMaterial(EditHistory& history, Scene& scene, const MaterialTarget& target,
    const std::vector<MaterialEdit>& edits, bool continueGesture) {
    auto* mesh = target.resolve(scene);
    if (!mesh) return false;
    MaterialPatch patch;
    std::set<std::string_view> seen;
    for (const auto& edit : edits) {
        const auto* parameter = materialParameter(edit.id);
        if (!parameter || !seen.insert(parameter->id).second) return false;
        if (edit.value) {
            if (!patch.after.set(parameter->id, *edit.value)) return false;
        } else if (target.scope() == MaterialScope::Shared) {
            return false;
        }
        if (matches(*mesh, target.scope(), *parameter, patch.after)) {
            patch.after.reset(parameter->id);
            continue;
        }
        patch.ids.push_back(parameter->id);
        if (target.scope() == MaterialScope::Shared)
            patch.before.capture(parameter->id, mesh->effectiveMaterialAsset()->material);
        else if (mesh->materialInstance)
            patch.before.copyFrom(parameter->id, mesh->materialInstance->overrides);
    }
    return !patch.ids.empty() && history.execute(scene, std::make_unique<MaterialCommand>(target, std::move(patch), continueGesture));
}

bool resetMaterialOverrides(EditHistory& history, Scene& scene, const MaterialTarget& target) {
    const auto* mesh = target.resolve(scene);
    if (!mesh || !mesh->hasMaterialOverrides() || target.scope() != MaterialScope::Instance) return false;
    std::vector<MaterialEdit> edits;
    for (const auto& parameter : materialSchema())
        if (mesh->materialInstance->overrides.find(parameter.id)) edits.push_back({std::string(parameter.id), std::nullopt});
    return editMaterial(history, scene, target, edits);
}

NAMESPACE_END
