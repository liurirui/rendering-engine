#include "ProjectDocument.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

NAMESPACE_START

NodeTransform::NodeTransform(const SceneNode& node)
    : position(node.getTransform().localPosition()), rotation(node.getTransform().localRotation()),
      scale(node.getTransform().localScale()), visible(node.isVisibleSelf()) {}

bool NodeTransform::operator==(const NodeTransform& other) const {
    return position == other.position && rotation == other.rotation && scale == other.scale && visible == other.visible;
}

bool NodeTransform::valid() const {
    const auto finite = [](glm::vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };
    return finite(position) && finite(rotation) && finite(scale) &&
        glm::all(glm::greaterThan(glm::abs(scale), glm::vec3(1.e-6f)));
}

void NodeTransform::write(SceneNode& node) const {
    auto& transform = node.getTransform();
    transform.setLocalPosition(position);
    transform.setLocalRotation(rotation);
    transform.setLocalScale(scale);
    node.setVisible(visible);
}

namespace {
bool invertible(const glm::dmat3& matrix) {
    const double size = glm::length(matrix[0]) * glm::length(matrix[1]) * glm::length(matrix[2]);
    return size > 0. && std::isfinite(size) && std::abs(glm::determinant(matrix)) > 1.e-7 * size;
}

// 引擎按 T S Rz Ry Rx 组合编辑矩阵。缩放来自三行的长度，符号沿用原值。
// 行向量不正交说明差值含剪切，不能近似写回。奇异欧拉角处选 X=0 再验证重组结果。
bool decompose(const glm::dmat4& matrix, NodeTransform& value) {
    const auto rows = glm::transpose(glm::dmat3(matrix));
    glm::dmat3 axes;
    for (int i = 0; i < 3; ++i) {
        const double scale = std::copysign(glm::length(rows[i]), double(value.scale[i]));
        if (!(std::abs(scale) > 1.e-6)) return false;
        value.scale[i] = float(scale);
        axes[i] = rows[i] / scale;
    }
    for (int i = 0; i < 3; ++i)
        if (std::abs(glm::dot(axes[i], axes[(i + 1) % 3])) > 1.e-5) return false;
    // 换父跨过镜像时必须再翻转一个缩放轴，保证后续提取的是旋转。
    if (glm::determinant(axes) < 0.) {
        value.scale.x = -value.scale.x;
        axes[0] = -axes[0];
    }
    const auto r = glm::transpose(axes);
    const double cy = std::hypot(r[0].x, r[0].y);
    const double y = std::atan2(-r[0].z, cy);
    const double x = cy > 1.e-7 ? std::atan2(r[1].z, r[2].z) : 0.;
    const double z = cy > 1.e-7 ? std::atan2(r[0].y, r[0].x) : std::atan2(-r[1].x, r[1].y);
    value.rotation = glm::degrees(glm::vec3(x, y, z));
    value.position = glm::vec3(matrix[3]);
    if (!value.valid()) return false;
    Transform check;
    check.setLocalScale(value.scale);
    check.setLocalRotation(value.rotation);
    const auto actual = glm::transpose(glm::dmat3(check.editMatrix()));
    for (int i = 0; i < 3; ++i)
        if (glm::length(actual[i] - rows[i]) > 2.e-5 * glm::length(rows[i])) return false;
    return true;
}

float snapped(const TransformDelta& delta) {
    if (!delta.snap) return delta.amount;
    if (delta.tool == TransformTool::Translate) return std::round(delta.amount * 4.f) * .25f;
    if (delta.tool == TransformTool::Rotate) return std::round(delta.amount / 15.f) * 15.f;
    return (std::max)(.1f, std::round(delta.amount * 10.f) * .1f);
}

std::optional<glm::dmat4> worldChange(const TransformDelta& delta) {
    const double amount = snapped(delta);
    const auto axis = glm::dvec3(delta.axis);
    const bool uniform = delta.tool == TransformTool::Scale && axis == glm::dvec3(0);
    if (!std::isfinite(delta.amount) || (!uniform && !(std::abs(glm::length(axis) - 1.) < 1.e-5))) return {};
    glm::dmat4 change(1);
    if (delta.tool == TransformTool::Translate) return glm::translate(change, axis * amount);
    if (delta.tool == TransformTool::Rotate) change = glm::rotate(change, glm::radians(amount), axis);
    else if (delta.tool == TransformTool::Scale && amount > 0. && delta.amount > 0.f) {
        // 仅改变沿操作轴的投影，垂直于轴的分量保持不变。
        const auto projection = uniform ? glm::dmat3(1) : glm::outerProduct(axis, axis);
        change = glm::dmat4(glm::dmat3(1) + (amount - 1.) * projection);
    } else return {};
    const glm::dvec3 pivot(delta.pivot);
    return glm::translate(glm::dmat4(1), pivot) * glm::translate(change, -pivot);
}
}

std::optional<NodeTransform> keepWorldTransform(const SceneNode& node, const glm::mat4& newParent) {
    if (!node.getParent()) return {};
    const auto validParent = [](const glm::dmat4& m) {
        return glm::transpose(m)[3] == glm::dvec4(0, 0, 0, 1) && invertible(glm::dmat3(m));
    };
    const glm::dmat4 from(node.getParent()->getTransform().worldMatrix()), to(newParent);
    if (!validParent(from) || !validParent(to)) return {};
    // W = P E B，B 不变，且可能奇异。只对新父矩阵求逆。
    const auto worldEdit = from * glm::dmat4(node.getTransform().editMatrix());
    NodeTransform next(node);
    if (!decompose(glm::inverse(to) * worldEdit, next)) return {};
    Transform check;
    check.setLocalPosition(next.position);
    check.setLocalScale(next.scale);
    check.setLocalRotation(next.rotation);
    const auto actual = to * glm::dmat4(check.editMatrix());
    for (int c = 0; c < 4; ++c)
        if (!(glm::length(actual[c] - worldEdit[c]) <= 2.e-5 * glm::length(worldEdit[c]))) return {};
    return next;
}

std::optional<glm::mat3> transformAxes(const SceneNode& primary, TransformAxisSpace space) {
    if (space == TransformAxisSpace::World) return glm::mat3(1);
    const glm::dmat3 m(primary.getTransform().worldMatrix());
    if (!invertible(m)) return {};
    const auto x = glm::normalize(m[0]);
    const auto z = glm::normalize(glm::cross(x, m[1]));
    return glm::mat3(x, glm::cross(z, x), z);
}

bool ProjectTransforms::Entry::matches(Scene& scene, const NodeTransform& expected) const {
    const auto* node = scene.findNode(target.node);
    if (!node || !(NodeTransform(*node) == expected) || (slot && !slot->resolve(scene))) return false;
    auto* parent = node->getParent();
    for (auto id : parents) {
        if (!parent || parent->getId() != id) return false;
        parent = parent->getParent();
    }
    return parent == nullptr;
}

struct ProjectTransforms::Command final : EditCommand {
    ProjectDocument& document;
    std::vector<Entry> entries;
    Command(ProjectDocument& owner, std::vector<Entry> changes) : document(owner), entries(std::move(changes)) {}
    bool apply(Scene& scene) override { return publish(scene, true); }
    bool revert(Scene& scene) override { return publish(scene, false); }
    bool publish(Scene& scene, bool forward) {
        if (&scene != &document.scene_ || document.previewing()) return false;
        // 先准备普通节点的脏标记，再无分配地发布整组。灯雾沿用对应的文档段。
        auto pending = document.unstoredNodes_;
        for (const auto& item : entries) {
            const auto& expected = forward ? item.before : item.current;
            const auto& next = forward ? item.current : item.before;
            if (!item.matches(scene, expected) || document.lighting().owns(item.target.node) != item.managed) return false;
            if (!item.managed) document.trackUnstored(pending, item.target.node, expected, next);
        }
        for (const auto& item : entries) {
            if (!(item.before == item.current))
                (forward ? item.current : item.before).write(*scene.findNode(item.target.node));
        }
        document.unstoredNodes_.swap(pending);
        return true;
    }
};

bool ProjectTransforms::begin(const std::vector<SelectionItem>& targets) {
    if (targets.empty() || document_.previewing()) return false;
    scene_.updateWorldTransforms();
    std::unordered_set<SceneNode::Id> ids;
    for (auto target : targets)
        if (!ids.insert(target.node).second) return false;
    std::vector<Entry> pending;
    for (auto target : targets) {
        auto* node = scene_.findNode(target.node);
        if (!node || !node->getParent()) return false;
        NodeTransform value(*node);
        if (!value.valid()) return false;
        const auto parent = node->getParent()->getTransform().worldMatrix();
        Entry item{target, {}, {}, value, value, parent, node->getTransform().editMatrix(), true,
            document_.lighting().owns(target.node)};
        if (target.slot) {
            auto* mesh = target.mesh(scene_);
            if (!mesh) return false;
            item.slot = MeshTarget::capture(scene_, *node, *mesh);
        }
        for (auto* p = node->getParent(); p; p = p->getParent()) {
            item.parents.push_back(p->getId());
            if (ids.count(p->getId())) item.root = false;
        }
        pending.push_back(std::move(item));
    }
    if (!document_.history().beginPreview()) return false;
    worldGesture_ = false;
    entries_ = std::move(pending);
    selectionCount_ = targets.size();
    return true;
}

bool ProjectTransforms::beginPlacement(const std::vector<SelectionItem>& selection) {
    // 原选择置于前段，补入未显式选中的实例根。begin 按祖先去重，
    // 同一实例的多个载体或根与子节点混选都只会写一次根变换。
    auto targets = selection;
    std::unordered_set<SceneNode::Id> ids;
    for (const auto& source : selection) ids.insert(source.node);
    for (const auto& source : selection) {
        const auto* target = source.transformNode(scene_);
        if (!target) return false;
        if (ids.insert(target->getId()).second) targets.push_back({target->getId()});
    }
    if (!begin(targets)) return false;
    selectionCount_ = selection.size();
    return true;
}

bool ProjectTransforms::matches(const std::vector<SelectionItem>& targets) const {
    return targets.size() == selectionCount_ && targets.size() <= entries_.size() &&
        std::equal(targets.begin(), targets.end(), entries_.begin(),
            [](const auto& source, const auto& entry) { return source == entry.target; });
}

bool ProjectTransforms::valid() const {
    return active() && std::all_of(entries_.begin(), entries_.end(), [&](const auto& item) {
        return item.matches(scene_, item.current) && document_.lighting().owns(item.target.node) == item.managed;
    });
}

bool ProjectTransforms::cancel() {
    for (const auto& item : entries_) {
        auto* node = scene_.findNode(item.target.node);
        if (!node || item.before == item.current) continue;
        // 外部改动可能只涉及显隐或另一个分量。仅回收仍等于本次预览的字段。
        NodeTransform value(*node);
        for (int i = 0; i < 3; ++i) {
            if (value.position[i] == item.current.position[i]) value.position[i] = item.before.position[i];
            if (value.rotation[i] == item.current.rotation[i]) value.rotation[i] = item.before.rotation[i];
            if (value.scale[i] == item.current.scale[i]) value.scale[i] = item.before.scale[i];
        }
        if (value.visible == item.current.visible) value.visible = item.before.visible;
        value.write(*node);
    }
    if (active()) document_.history().endPreview();
    entries_.clear();
    return false;
}

bool ProjectTransforms::show(const std::vector<NodeTransform>& next) {
    if (!valid()) return cancel();
    for (const auto& value : next)
        if (!value.valid()) return cancel();
    for (std::size_t i = 0; i < next.size(); ++i) {
        auto& item = entries_[i];
        if (item.current == next[i]) continue;
        item.current = next[i];
        item.current.write(*scene_.findNode(item.target.node));
    }
    return true;
}

bool ProjectTransforms::validWorldTargets() const {
    if (!valid()) return false;
    scene_.updateWorldTransforms();
    for (const auto& item : entries_) {
        auto* node = scene_.findNode(item.target.node);
        auto* mesh = item.target.mesh(scene_);
        if (!scene_.isVisibleInHierarchy(node) || (mesh && !mesh->visible)) return false;
        // 已选祖先的预览会改变后代世界矩阵。只核对实际需要求逆的根目标父矩阵。
        if (item.root && (node->getParent()->getTransform().worldMatrix() != item.parentWorld ||
            !invertible(glm::dmat3(item.parentWorld)))) return false;
    }
    return true;
}

bool ProjectTransforms::preview(const TransformDelta& delta) {
    const auto world = worldChange(delta);
    if (!world || !validWorldTargets()) return cancel();
    worldGesture_ = true;
    std::vector<NodeTransform> next;
    for (const auto& item : entries_) {
        auto& value = next.emplace_back(item.before);
        // 已选祖先会带动整棵子树，仍需验证后代身份，但不再给它叠加差值。
        if (!item.root) continue;
        const glm::dmat4 parent(item.parentWorld);
        if (*world == glm::dmat4(1)) continue;
        const auto local = glm::inverse(parent) * *world * parent * glm::dmat4(item.editMatrix);
        if (delta.tool == TransformTool::Translate) value.position = glm::vec3(local[3]);
        else if (!decompose(local, value)) return cancel();
    }
    return show(next);
}

bool ProjectTransforms::previewLocal(SelectionItem target, const NodeTransform& value) {
    if (!active() && !begin({target})) return false;
    if (worldGesture_ || entries_.size() != 1 || !(entries_.front().target == target)) return cancel();
    return show({value});
}

bool ProjectTransforms::previewPlacementLocal(SelectionItem source, const NodeTransform& value) {
    if (!active() && !beginPlacement({source})) return false;
    if (worldGesture_ || !matches({source})) return cancel();
    const auto* target = source.transformNode(scene_);
    if (!target || entries_.back().target.node != target->getId()) return cancel();
    // 单选提升到实例根时，第一项只校验原始命中，不将根数值写回网格。
    if (entries_.size() == 1) return show({value});
    return show({entries_.front().before, value});
}

bool ProjectTransforms::setVisible(SceneNode& node, bool visible) {
    if (document_.previewing() || scene_.findNode(node.getId()) != &node) return false;
    NodeTransform value(node);
    value.visible = visible;
    return previewLocal({node.getId()}, value) && finish(true);
}

bool ProjectTransforms::finish(bool commit) {
    const bool ready = commit && worldGesture_ ? validWorldTargets() : valid();
    if (!ready) return cancel();
    const auto changed = std::any_of(entries_.begin(), entries_.end(),
        [](const auto& item) { return !(item.before == item.current); });
    if (!commit || !changed) {
        cancel();
        return true;
    }
    auto completed = std::move(entries_);
    entries_.clear();
    for (const auto& item : completed)
        if (!(item.before == item.current)) item.before.write(*scene_.findNode(item.target.node));
    document_.history().endPreview();
    return document_.history().execute(scene_, std::make_unique<Command>(document_, std::move(completed)));
}

NAMESPACE_END
