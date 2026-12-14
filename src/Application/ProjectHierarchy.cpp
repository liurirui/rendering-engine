#include "ProjectDocument.h"

#include <algorithm>
#include <set>

NAMESPACE_START

namespace {
using Id = SceneNode::Id;

// 比较同一父节点下的次序，忽略不同父节点在前序遍历中的相对位置。
void groupByParent(Scene::Hierarchy& order) {
    std::stable_sort(order.begin(), order.end(),
        [](const Scene::Link& a, const Scene::Link& b) { return a.parent < b.parent; });
}
}

class ProjectDocument::Reparent final : public EditCommand {
public:
    explicit Reparent(ProjectDocument& document) : owner(document), before(document.scene_.hierarchy()) {}
    struct Edit {
        Id id;
        NodeTransform from, to;
    };
    ProjectDocument& owner;
    Scene::Hierarchy before, after;
    std::vector<Edit> edits;

    bool apply(Scene& scene) override { return publish(scene, true); }
    bool revert(Scene& scene) override { return publish(scene, false); }

private:
    bool publish(Scene& scene, bool forward) {
        if (&scene != &owner.scene_ || owner.previewing()) return false;
        const auto& expected = forward ? before : after;
        auto desired = forward ? after : before;
        auto current = scene.hierarchy();
        // 宿主仍可在命令以外追加整棵模型。只容许新的根及其子树，不能接管旧节点。
        if (current.size() > expected.size()) {
            std::set<Id> known;
            for (const auto& link : expected) known.insert(link.node);
            for (const auto& link : current) {
                if (known.count(link.node)) continue;
                if (known.count(link.parent)) return false;
                desired.push_back(link);
            }
            current.erase(std::remove_if(current.begin(), current.end(),
                [&](const Scene::Link& link) { return !known.count(link.node); }), current.end());
        }
        groupByParent(current);
        if (current != expected) return false;
        auto pending = owner.unstoredNodes_;
        for (const auto& edit : edits) {
            const auto& old = forward ? edit.from : edit.to;
            if (!(NodeTransform(*scene.findNode(edit.id)) == old)) return false;
            trackUnstored(pending, edit.id, old, forward ? edit.to : edit.from);
        }
        if (!scene.setHierarchy(desired)) return false;
        for (const auto& edit : edits) (forward ? edit.to : edit.from).write(*scene.findNode(edit.id));
        owner.unstoredNodes_.swap(pending);
        scene.notifyMeshEdit();
        return true;
    }
};

bool ProjectDocument::reparent(const std::vector<Id>& ids, Id parent, Keep keep) try {
    if (previewing() || ids.empty() || (keep != Keep::World && keep != Keep::Local)) return false;
    const auto nodes = nodeTable(instances_);
    if (parent && !nodes.contains(parent)) return false;
    const std::set<Id> selected(ids.begin(), ids.end());
    if (selected.size() != ids.size()) return false;
    for (auto id : ids)
        if (!nodes.contains(id)) return false;
    auto* target = parent ? scene_.findNode(parent) : nullptr;
    for (auto* p = target; p; p = p->getParent())
        if (selected.count(p->getId())) return false;

    scene_.updateWorldTransforms();
    const auto to = target ? target->getTransform().worldMatrix() : glm::mat4(1);
    auto command = std::make_unique<Reparent>(*this);
    for (const auto& link : command->before) {
        auto* node = scene_.findNode(link.node);
        bool move = selected.count(link.node) && link.parent != parent;
        for (auto* p = node->getParent(); move && p; p = p->getParent())
            if (selected.count(p->getId())) move = false;
        if (!move) {
            command->after.push_back(link);
            continue;
        }
        const auto root = scene_.modelPlaybackRootId(link.node);
        if (root && root != link.node) return false;
        NodeTransform from(*node);
        if (!from.valid()) return false;
        auto next = keep == Keep::World ? keepWorldTransform(*node, to) : std::optional<NodeTransform>(from);
        if (!next) return false;
        command->edits.push_back({link.node, from, *next});
    }
    if (command->edits.empty()) return false;
    for (const auto& edit : command->edits) command->after.push_back({edit.id, parent});
    groupByParent(command->before);
    groupByParent(command->after);
    return history_.execute(scene_, std::move(command));
} catch (const std::invalid_argument&) {
    return false;
}

NAMESPACE_END
