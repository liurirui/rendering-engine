#include "ProjectDocument.h"
#include "ProjectRootOrder.h"
#include "ProjectText.h"

#include <algorithm>
#include <set>

NAMESPACE_START

namespace {
using Id = SceneNode::Id;

// 保存实际父子关系，避免相同前序下的外部改挂穿过撤销检查。
Scene::Hierarchy structure(const SceneNode& root) {
    Scene::Hierarchy result;
    const auto visit = [&](auto&& self, const SceneNode& node, Id parent) -> void {
        result.push_back({node.getId(), parent});
        for (const auto& child : node.getChildren()) self(self, *child, node.getId());
    };
    visit(visit, root, 0);
    return result;
}

std::vector<Id> subtree(const SceneNode& root) {
    std::vector<Id> ids;
    for (const auto& link : structure(root)) ids.push_back(link.node);
    return ids;
}

Id parentId(const SceneNode& node) {
    auto* parent = node.getParent();
    return parent && parent->getParent() ? parent->getId() : 0;
}
}

// 一棵用户子树可以含多个模型或组。命令持有离场对象，挂回时同时恢复文档顺序和显示顺序。
class ProjectDocument::ObjectCommand final : public EditCommand {
public:
    ObjectCommand(ProjectDocument& owner, const SceneNode& node, std::vector<Instance> records, Id parent)
        : document(owner), tree(structure(node)), entries(std::move(records)), parent(parent) {
        for (const auto& entry : entries) roots.insert(entry.root);
    }

    bool apply(Scene& scene) override { return adding ? attach(scene) : detach(scene); }
    bool revert(Scene& scene) override { return adding ? detach(scene) : attach(scene); }
    bool adding = false;
    std::unique_ptr<SceneNode> object;

private:
    bool attach(Scene& scene) {
        if (&scene != &document.scene_ || !object || document.previewing() ||
            document.instances_.size() + entries.size() > maxInstances) return false;
        auto* target = parent ? scene.findNode(parent) : nullptr;
        SceneNode* sibling;
        if ((parent && !target) || !order.resolve(scene, sibling, target)) return false;
        auto next = document.instances_;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& entry = entries[i];
            const auto position = positions.empty() ? next.size() : positions[i];
            if (position > next.size() || entry.nodes.empty() || document.modelInstanceNode(entry.id)) return false;
            next.insert(next.begin() + position, entry);
        }
        if (!withinParticleBudget(next)) return false;
        auto* node = object.get();
        if (!scene.attach(std::move(object), target)) return false;
        if (sibling && !scene.moveBefore(*node, *sibling)) {
            object = scene.detach(node);
            return false;
        }
        document.instances_.swap(next);
        scene.notifyMeshEdit();
        return true;
    }

    bool detach(Scene& scene) {
        if (&scene != &document.scene_ || object || document.previewing()) return false;
        auto* node = scene.findNode(tree.front().node);
        if (!node || parentId(*node) != parent || structure(*node) != tree || !order.remember(*node)) return false;
        std::vector<Instance> next;
        positions.clear();
        for (std::size_t i = 0; i < document.instances_.size(); ++i) {
            const auto& entry = document.instances_[i];
            if (!roots.count(entry.root)) next.push_back(entry);
            else {
                if (positions.size() >= entries.size() || entry.id != entries[positions.size()].id) return false;
                positions.push_back(i);
            }
        }
        if (positions.size() != entries.size()) return false;
        object = scene.detach(node);
        if (!object) return false;
        document.instances_.swap(next);
        scene.notifyMeshEdit();
        return true;
    }

    ProjectDocument& document;
    Scene::Hierarchy tree;
    std::set<Id> roots;
    std::vector<Instance> entries;
    std::vector<std::size_t> positions;
    Id parent;
    ProjectRootOrder order;
};

SceneNode::Id ProjectDocument::insertObject(std::unique_ptr<SceneNode> root, std::vector<Instance> instances, Id parent) {
    if (!root || instances.empty() || previewing()) return 0;
    const auto id = root->getId();
    auto command = std::make_unique<ObjectCommand>(*this, *root, std::move(instances), parent);
    command->adding = true;
    command->object = std::move(root);
    return history_.execute(scene_, std::move(command)) ? id : 0;
}

Weather ProjectDocument::visibleWeather() const {
    Weather result;
    for (const auto& entry : instances_) {
        if (isWeather(entry.effect.weather) && scene_.isVisibleInHierarchy(scene_.findNode(entry.root)))
            result.enable(entry.effect.weather, entry.effect.controls);
    }
    return result;
}

const NodeEffect* ProjectDocument::nodeEffect(SceneNode::Id id) const {
    for (const auto& entry : instances_)
        if (entry.root == id && (entry.effect.emitter || isWeather(entry.effect.weather))) return &entry.effect;
    return nullptr;
}

SceneNode::Id ProjectDocument::createGroup(std::string name, WeatherKind weather) {
    if (!project_text::validId(name) || (weather != WeatherKind::None && !isWeather(weather))) return 0;
    auto root = std::make_unique<SceneNode>(name);
    Instance entry{newPersistentId(), {}, *root};
    entry.group = std::move(name);
    entry.effect.weather = weather;
    return insertObject(std::move(root), {entry});
}

std::vector<ProjectDocument::Instance> ProjectDocument::subtreeInstances(const SceneNode& node) const {
    const auto all = subtree(node);
    const std::set<Id> inside(all.begin(), all.end());
    std::size_t covered = 0;
    std::vector<Instance> result;
    for (const auto& entry : instances_) {
        const bool belongs = inside.count(entry.root) != 0;
        for (const auto& binding : entry.nodes)
            if (bool(inside.count(binding.runtime)) != belongs) return {};
        if (belongs) {
            covered += entry.nodes.size();
            result.push_back(entry);
        }
    }
    if (covered != all.size()) return {};
    return result;
}

bool ProjectDocument::isObjectRoot(Id id) const {
    return scene_.findNode(id) && std::any_of(instances_.begin(), instances_.end(),
        [id](const auto& item) { return item.root == id; });
}

SceneNode::Id ProjectDocument::duplicateObject(Id id) {
    auto* node = scene_.findNode(id);
    if (previewing() || !node) return 0;
    auto entries = subtreeInstances(*node);
    if (entries.empty()) return 0;
    auto copy = scene_.copySubtree(*node);
    if (!copy) return 0;
    const auto from = subtree(*node), to = subtree(*copy);
    if (from.size() != to.size()) return 0;
    std::map<Id, Id> remap;
    for (std::size_t i = 0; i < from.size(); ++i) remap.emplace(from[i], to[i]);
    // 来源父链可能不同于显示层级。仅替换实例前缀和运行期身份，保留原始槽路径。
    for (auto& entry : entries) {
        const auto next = newPersistentId();
        entry.root = remap.at(entry.root);
        for (auto& binding : entry.nodes) {
            binding.key.replace(std::string_view("instance/").size(), entry.id.size(), next);
            binding.runtime = remap.at(binding.runtime);
            if (binding.parent) binding.parent = remap.at(binding.parent);
        }
        entry.id = next;
    }
    return insertObject(std::move(copy), std::move(entries), parentId(*node));
}

bool ProjectDocument::removeObject(Id id) {
    auto* node = scene_.findNode(id);
    if (previewing() || !node) return false;
    auto entries = subtreeInstances(*node);
    if (entries.empty()) return false;
    // 其他实例可能从本模型换入材质。最后一个来源消失会让存档无法再解析该绑定。
    const auto all = subtree(*node);
    const std::set<Id> removed(all.begin(), all.end());
    std::set<const MaterialAsset*> sources, assigned;
    for (const auto* other : scene_.getMeshNodes()) {
        if (removed.count(other->getId())) continue;
        for (const auto& mesh : other->getMeshes()) {
            sources.insert(mesh->originalMaterialAsset().get());
            assigned.insert(mesh->effectiveMaterialAsset().get());
        }
    }
    for (const auto* asset : assigned)
        if (!sources.count(asset)) return false;
    auto command = std::make_unique<ObjectCommand>(*this, *node, std::move(entries), parentId(*node));
    return history_.execute(scene_, std::move(command));
}

NAMESPACE_END
