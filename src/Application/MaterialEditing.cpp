#include "MaterialEditing.h"
#include <Assets/AssetTypes.h>
#include <algorithm>
#include <set>

NAMESPACE_START

namespace {
std::string materialKey(const Mesh& mesh) {
    if (!mesh.source) return {};
    if (!mesh.primitiveId.empty()) {
        const auto material = mesh.source->materials.find(mesh.materialSlot);
        if (mesh.source->meshKey.empty() || material == mesh.source->materials.end() ||
            material->second != mesh.effectiveMaterialAsset()) return {};
        return mesh.source->meshKey + "/slot/" + std::to_string(mesh.materialSlot.size()) + ":" + mesh.materialSlot;
    }
    if (mesh.source->material != mesh.effectiveMaterialAsset()) return {};
    return mesh.source->materialKey;
}
}

std::optional<MaterialTarget> MaterialTarget::capture(const Scene& scene, const Mesh& mesh, MaterialScope scope) {
    const auto slot = MeshTarget::capture(scene, mesh);
    return slot ? fromSlot(*slot, mesh, scope) : std::nullopt;
}

std::optional<MaterialTarget> MaterialTarget::capture(Scene& scene, const MeshTarget& slot, MaterialScope scope) {
    const auto* mesh = slot.resolve(scene);
    return mesh ? fromSlot(slot, *mesh, scope) : std::nullopt;
}

std::optional<MaterialTarget> MaterialTarget::fromSlot(const MeshTarget& slot, const Mesh& mesh, MaterialScope scope) {
    if (!mesh.effectiveMaterialAsset() || (scope != MaterialScope::Instance && scope != MaterialScope::Shared))
        return std::nullopt;
    MaterialTarget result;
    result.mesh_ = slot;
    result.asset_ = mesh.effectiveMaterialAsset();
    result.assetKey_ = materialKey(mesh);
    result.scope_ = scope;
    return result;
}

bool MaterialTarget::sameTarget(const MaterialTarget& other) const {
    return mesh_.sameTarget(other.mesh_) && scope_ == other.scope_ && assetKey_ == other.assetKey_ &&
        sameAssetVersion(asset_, other.asset_);
}

Mesh* MaterialTarget::resolve(Scene& scene) const {
    auto* mesh = mesh_.resolve(scene);
    if (!mesh) return nullptr;
    const auto asset = mesh->effectiveMaterialAsset();
    if (!asset || !sameAssetVersion(asset_, std::weak_ptr{asset}) || materialKey(*mesh) != assetKey_) return nullptr;
    return mesh;
}

std::vector<SceneNode::Id> MaterialTarget::affectedNodes(Scene& scene) const {
    const auto* mesh = resolve(scene);
    if (!mesh) return {};
    if (scope_ == MaterialScope::Instance) return {mesh_.nodeId()};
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

namespace {
// 不允许共享编辑把没有该坐标集的继承对象指向缺失属性。
bool supportsUV(Scene& scene, const MaterialTarget& target, const Mesh& mesh, std::string_view id, unsigned set) {
    const auto* geometry = mesh.gpuResource();
    if (!geometry || !geometry->hasUV(set)) return false;
    if (target.scope() == MaterialScope::Instance) return true;
    const auto asset = mesh.effectiveMaterialAsset();
    for (const auto* node : scene.getMeshNodes()) {
        for (const auto& slot : node->getMeshes()) {
            if (slot->effectiveMaterialAsset() != asset) continue;
            if (slot->materialInstance() && slot->materialInstance()->overrides.find(id)) continue;
            const auto* other = slot->gpuResource();
            if (!other || !other->hasUV(set)) return false;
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
    const auto* actual = mesh.materialInstance() ? mesh.materialInstance()->overrides.find(parameter.id) : nullptr;
    return actual && expected ? sameMaterialValue(*actual, *expected) : actual == expected;
}

struct Publication {
    Mesh* mesh = nullptr;
    const MaterialOverrides* shared = nullptr;
    std::shared_ptr<MaterialInstance> instance;

    bool publish() {
        if (!shared) return mesh->publishMaterialInstance(std::move(instance));
        shared->applyTo(mesh->effectiveMaterialAsset()->material);
        return true;
    }
};

class MaterialCommand final : public EditCommand {
public:
    MaterialCommand(const MaterialTarget& target, MaterialPatch patch, bool continuation)
        : target_(target), patch_(std::move(patch)), continuation_(continuation) {}

    bool apply(Scene& scene) override { return transition(scene, true); }
    bool revert(Scene& scene) override { return transition(scene, false); }

    void restoreSharedPreview(const std::weak_ptr<MaterialAsset>& original) const {
        // 拖动中若原槽消失，其他实例仍可能引用原资产。仅恢复仍等于本次预览的参数。
        const auto asset = original.lock();
        if (!asset || target_.scope() != MaterialScope::Shared) return;
        for (auto id : patch_.ids) {
            const auto* expected = patch_.after.find(id);
            if (!expected || !sameMaterialValue(materialParameter(id)->read(asset->material), *expected)) return;
        }
        patch_.before.applyTo(asset->material);
    }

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

    bool prepare(Scene& scene, bool forward, Publication& result) const {
        const auto& expected = forward ? patch_.before : patch_.after;
        const auto& replacement = forward ? patch_.after : patch_.before;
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

        result.mesh = mesh;
        if (target_.scope() == MaterialScope::Shared) {
            result.shared = &replacement;
        } else {
            // 先构造完整候选，分配失败时保留原实例；其他参数可能已由独立操作更新。
            MaterialOverrides next;
            if (mesh->materialInstance()) next = mesh->materialInstance()->overrides;
            for (auto id : patch_.ids) next.copyFrom(id, replacement);
            if (!next.empty()) {
                result.instance = std::make_shared<MaterialInstance>(mesh->effectiveMaterialAsset());
                result.instance->overrides = std::move(next);
            }
        }
        return true;
    }

private:
    bool transition(Scene& scene, bool forward) {
        Publication result;
        return prepare(scene, forward, result) && result.publish();
    }

    MaterialTarget target_;
    MaterialPatch patch_;
    bool continuation_;
};

bool buildPatch(Scene& scene, const MaterialTarget& target, const std::vector<MaterialEdit>& edits, MaterialPatch& patch) {
    auto* mesh = target.resolve(scene);
    if (!mesh) return false;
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
        else if (mesh->materialInstance())
            patch.before.copyFrom(parameter->id, mesh->materialInstance()->overrides);
    }
    return true;
}
}

bool editMaterial(EditHistory& history, Scene& scene, const MaterialTarget& target,
    const std::vector<MaterialEdit>& edits, bool continueGesture) {
    MaterialPatch patch;
    return buildPatch(scene, target, edits, patch) && !patch.ids.empty() &&
        history.execute(scene, std::make_unique<MaterialCommand>(target, std::move(patch), continueGesture));
}

bool resetMaterialOverrides(EditHistory& history, Scene& scene, const MaterialTarget& target) {
    const auto* mesh = target.resolve(scene);
    if (!mesh || !mesh->hasMaterialOverrides() || target.scope() != MaterialScope::Instance) return false;
    std::vector<MaterialEdit> edits;
    for (const auto& parameter : materialSchema())
        if (mesh->materialInstance()->overrides.find(parameter.id)) edits.push_back({std::string(parameter.id), std::nullopt});
    return editMaterial(history, scene, target, edits);
}

struct MaterialPreview::Batch final : EditCommand {
    struct Member {
        MaterialTarget target;
        std::uint64_t binding;
        std::weak_ptr<MaterialAsset> asset;
        std::optional<MaterialCommand> command;
        // 只在预览期借助写时复制的实例恢复旧值，提交后历史仍按参数差量处理。
        std::shared_ptr<MaterialInstance> original;
        // 需强持有本次发布值，令外部 ensureMaterialInstance 在写入时分离，不能原地改变预览。
        std::shared_ptr<MaterialInstance> installed;
    };
    std::vector<Member> members;
    std::string id;
    bool changed = false;

    bool apply(Scene& scene) override { return publish(scene, true); }
    bool revert(Scene& scene) override { return publish(scene, false); }
    bool publish(Scene& scene, bool forward) {
        std::vector<Publication> prepared;
        for (const auto& item : members) {
            if (!item.target.resolve(scene)) return false;
            if (item.command && !item.command->prepare(scene, forward, prepared.emplace_back())) return false;
        }
        // 所有候选均基于当前绑定构造，发布期间不换绑，也不调用外部回调。
        for (auto& result : prepared) {
            if (!result.publish()) return false;
        }
        return true;
    }

    // 取消和下一次预览都回到按下时的值。个别目标已离开场景也要恢复仍有效的成员。
    bool restore(Scene& scene) {
        bool current = true;
        for (auto& item : members) {
            auto* mesh = item.target.resolve(scene);
            if (!mesh || mesh->materialBindingRevision() != item.binding) {
                current = false;
                // 换绑同一实例时仍须撤掉临时值。新实例即使字段相等也不能写入。
                if (mesh && item.installed && mesh->materialInstance() == item.installed)
                    mesh->publishMaterialInstance(std::move(item.original));
                if (item.command) item.command->restoreSharedPreview(item.asset);
                continue;
            }
            if (members.size() > 1 && (!mesh->visible || !scene.isVisibleInHierarchy(scene.findNode(item.target.nodeId()))))
                current = false;
            if (!item.command) continue;
            if (item.target.scope() == MaterialScope::Shared) {
                if (!item.command->revert(scene)) current = false;
            } else if (mesh->materialInstance() && mesh->materialInstance() == item.installed) {
                if (!mesh->publishMaterialInstance(std::move(item.original))) current = false;
            } else {
                // 外部写入已更换了实例，仅回退仍匹配的预览参数。
                if (!item.command->revert(scene)) current = false;
            }
            item.original.reset();
            item.installed.reset();
        }
        return current;
    }
};

MaterialPreview::MaterialPreview(Scene& scene, EditHistory& history) : scene_(scene), history_(history) {}
MaterialPreview::~MaterialPreview() {
    if (batch_) finish(false);
}

bool MaterialPreview::update(const std::vector<MaterialTarget>& targets, std::string_view id, const MaterialValue& value) {
    if (batch_) {
        auto old = std::move(batch_);
        const bool restored = old->restore(scene_);
        history_.endPreview();
        if (!restored || old->id != id || old->members.size() != targets.size()) return false;
        for (std::size_t i = 0; i < targets.size(); ++i)
            if (!targets[i].sameTarget(old->members[i].target)) return false;
    }
    const auto* parameter = materialParameter(id);
    if (history_.previewing() || !parameter || targets.empty()) return false;
    auto next = std::make_unique<Batch>();
    next->id = id;
    std::set<const Mesh*> seen;
    for (const auto& target : targets) {
        const auto* mesh = target.resolve(scene_);
        const bool shared = target.scope() == MaterialScope::Shared;
        if (!mesh || !seen.insert(mesh).second || (targets.size() > 1 && shared)) return false;
        if (targets.size() > 1 && (!mesh->visible || !scene_.isVisibleInHierarchy(scene_.findNode(target.nodeId()))))
            return false;
        const auto material = shared ? mesh->effectiveMaterialAsset()->material : mesh->resolvedMaterial();
        if (!parameter->appliesTo(material)) return false;
        Batch::Member member{target, mesh->materialBindingRevision(), mesh->effectiveMaterialAsset()};
        MaterialPatch patch;
        if (!buildPatch(scene_, target, {{next->id, value}}, patch)) return false;
        // 回到原有效值不制造同值覆盖。需要显式锁定继承值时仍使用检查器的覆盖按钮。
        if (!patch.ids.empty() && !sameMaterialValue(parameter->read(material), value)) {
            member.command.emplace(target, std::move(patch), false);
            next->changed = true;
        }
        next->members.push_back(std::move(member));
    }
    // 末项是控件显示的主选值。拖回起点时恢复每个成员，而非用主选值覆盖混合值。
    if (!next->members.back().command) {
        for (auto& member : next->members) member.command.reset();
        next->changed = false;
    }
    for (auto& item : next->members)
        if (item.command && item.target.scope() == MaterialScope::Instance)
            item.original = item.target.resolve(scene_)->materialInstance();
    if (!next->apply(scene_)) return false;
    for (auto& item : next->members)
        if (item.command && item.target.scope() == MaterialScope::Instance)
            item.installed = item.target.resolve(scene_)->materialInstance();
    history_.beginPreview();
    batch_ = std::move(next);
    return true;
}

bool MaterialPreview::finish(bool commit) {
    if (!batch_) return false;
    auto batch = std::move(batch_);
    const bool restored = batch->restore(scene_);
    history_.endPreview();
    return restored && (!commit || !batch->changed || history_.execute(scene_, std::move(batch)));
}

NAMESPACE_END
