#include "WorkbenchSelection.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace realtimerenderingengine {
namespace {
bool available(const Scene& scene, SelectionItem item) {
    return scene.findNode(item.node) && (!item.slot || item.mesh(scene));
}

SelectionItem resolveTarget(const SceneNode& node, std::optional<Mesh::SlotId> slot, SelectionScope scope) {
    if (scope == SelectionScope::Object && !node.getLight() && !node.getFogMedium()) {
        // 最近的模型根界定一个实例。不能沿父链一直选到装着多辆车的组或场景根。
        for (const auto* owner = &node; owner; owner = owner->getParent())
            if (owner->isModelInstanceRoot()) return {owner->getId()};
    }
    return {node.getId(), slot};
}

void appendVisible(const SceneNode& node, std::vector<SceneNode::Id>& order, SelectionScope scope) {
    if (!node.isVisibleSelf()) return;
    if (resolveTarget(node, {}, scope).node == node.getId()) order.push_back(node.getId());
    for (const auto& child : node.getChildren()) appendVisible(*child, order, scope);
}

void expand(Bounds& bounds, const Bounds& part) {
    if (!part.isValid()) return;
    bounds.encapsulate(part.min);
    bounds.encapsulate(part.max);
}

// 框选只测试节点自身，不以子树包围盒重复选中容器。聚焦节点时则包含整棵可见子树。
Bounds objectBounds(const Scene& scene, const SceneNode& node, bool subtree) {
    Bounds result = scene.visibleNodeMeshBounds(node);
    const auto& world = node.getTransform().worldMatrix();
    if (node.getLight()) result.encapsulate(glm::vec3(world[3]));
    if (node.getFogMedium()) expand(result, Bounds{glm::vec3(-1), glm::vec3(1)}.transformed(world));
    if (subtree) {
        for (const auto& child : node.getChildren())
            if (child->isVisibleSelf()) expand(result, objectBounds(scene, *child, true));
    }
    return result;
}
}

Mesh* SelectionItem::mesh(const Scene& scene) const {
    const auto* object = slot ? scene.findNode(node) : nullptr;
    return object ? object->findMesh(*slot) : nullptr;
}

SceneNode* SelectionItem::transformNode(const Scene& scene) const {
    auto* object = scene.findNode(node);
    if (!object) return nullptr;
    const auto* picked = slot ? object->findMesh(*slot) : nullptr;
    if (slot && !picked) return nullptr;
    const auto root = scene.modelPlaybackRootId(node);
    if (!root || root == node || object->getLight() || object->getFogMedium()) return object;

    // 载体与骨架分属不同分支时，蒙皮会抵消载体的局部变换。选中蒙皮槽时整体放置。
    // 无槽的树选、框选只提升纯蒙皮载体，保留无网格骨骼、混合节点和刚性附件的独立编辑。
    const auto& meshes = object->getMeshes();
    const bool skinned = picked ? picked->hasSkinBinding() : !meshes.empty() &&
        std::all_of(meshes.begin(), meshes.end(), [](const auto& mesh) { return mesh->hasSkinBinding(); });
    return skinned ? scene.findNode(root) : object;
}

bool WorkbenchSelection::contains(Id id) const {
    return std::any_of(items_.begin(), items_.end(), [id](auto item) { return item.node == id; });
}

void WorkbenchSelection::sync(const Scene& scene) {
    if (scene_ != scene.getInstanceId()) {
        *this = {};
        scene_ = scene.getInstanceId();
        return;
    }
    items_.erase(std::remove_if(items_.begin(), items_.end(),
        [&](auto item) { return !available(scene, item); }), items_.end());
    if (!available(scene, locked_)) locked_ = {};
    if (!contains(anchor_)) anchor_ = primary().node;
}

void WorkbenchSelection::include(SelectionItem item, bool toggle) {
    auto it = std::find_if(items_.begin(), items_.end(), [&](auto old) { return old.node == item.node; });
    if (it != items_.end()) {
        items_.erase(it);
        if (toggle) return;
    }
    items_.push_back(item);
}

void WorkbenchSelection::choose(const Scene& scene, SelectionItem item, bool toggle, bool range,
    SelectionScope scope) {
    sync(scene);
    if (!item.node) {
        if (!toggle && !range) {
            items_.clear();
            anchor_ = 0;
        }
        return;
    }
    const auto* node = scene.findNode(item.node);
    if (!node || (item.slot && !node->findMesh(*item.slot))) return;
    item = resolveTarget(*node, item.slot, scope);
    if (const auto* anchor = range ? scene.findNode(anchor_) : nullptr) {
        // 起点可能是刚才 Alt 点选的零件，范围两端按本次操作的粒度解释。
        const Id start = resolveTarget(*anchor, {}, scope).node;
        std::vector<Id> order;
        for (const auto& root : scene.getRootChildren()) appendVisible(*root, order, scope);
        auto first = std::find(order.begin(), order.end(), start);
        auto last = std::find(order.begin(), order.end(), item.node);
        if (first != order.end() && last != order.end()) {
            if (first > last) std::swap(first, last);
            if (!toggle) items_.clear();
            for (; first <= last; ++first) include({*first}, false);
            include(item, false);
            anchor_ = start;
            return;
        }
    }
    if (!toggle) items_.clear();
    include(item, toggle);
    anchor_ = primary().node;
}

void WorkbenchSelection::box(const Scene& scene, const PresentedViewport& view, glm::vec2 a, glm::vec2 b,
    bool toggle, bool add, SelectionScope scope) {
    sync(scene);
    if (view.scene != scene_ || view.meshRevision != scene.meshEditRevision() || view.remapped ||
        view.content != EditorDisplayContent::Scene || view.layout.presentation || !view.layout.visible.contains(a)) return;
    if (!toggle && !add) items_.clear();
    const auto& image = view.layout.image;
    const auto projection = view.camera.viewProjection();
    std::unordered_set<Id> visited;
    for (const auto* node : scene.getVisibleRenderNodes()) {
        if (!node->isPickable()) continue;
        const auto bounds = objectBounds(scene, *node, false);
        if (!bounds.isValid()) continue;
        const auto clip = projection * glm::vec4(bounds.center(), 1.f);
        if (!(clip.w > 0.f) || !(std::abs(clip.z) <= clip.w)) continue;
        const auto uv = glm::vec2(.5f) + glm::vec2(.5f, -.5f) * glm::vec2(clip) / clip.w;
        const auto point = glm::vec2(image.origin) + uv * glm::vec2(image.size);
        if (!view.layout.visible.contains(point) || glm::any(glm::lessThan(point, glm::min(a, b))) ||
            glm::any(glm::greaterThan(point, glm::max(a, b)))) continue;
        // 一个框可能命中同一实例的多个部件，Ctrl 切换只能执行一次。
        const auto target = resolveTarget(*node, {}, scope);
        if (visited.insert(target.node).second) include(target, toggle);
    }
    anchor_ = primary().node;
}

Bounds WorkbenchSelection::bounds(const Scene& scene) const {
    Bounds result;
    if (scene_ != scene.getInstanceId()) return result;
    for (auto item : items_) {
        const auto* node = scene.findNode(item.node);
        if (!scene.isVisibleInHierarchy(node)) continue;
        if (!item.slot) expand(result, objectBounds(scene, *node, true));
        else if (auto* mesh = item.mesh(scene)) expand(result, scene.visibleWorldBounds(*node, mesh));
    }
    return result;
}

bool WorkbenchSelection::focus(const Scene& scene, Camera& camera, float aspect) const {
    const auto target = bounds(scene);
    if (!target.isValid() || !(aspect > 0.f) || !std::isfinite(aspect)) return false;
    // 无几何的灯只提供一个点，至少为图标周围留出半米的观察半径。
    const float radius = (std::max)(glm::length(target.extents()), .5f);
    const float halfAngle = std::atan(std::tan(glm::radians(.5f * camera.verticalFov())) * (std::min)(1.f, aspect));
    const float distance = (std::max)(radius + Camera::nearPlane, 1.15f * radius / std::sin(halfAngle));
    const auto eye = target.center() - distance * camera.forward();
    if (!(distance + radius < Camera::farPlane) || !std::isfinite(glm::length(eye))) return false;
    camera.setPosition(eye);
    return true;
}

}
