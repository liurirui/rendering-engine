#include "SceneNode.h"
#include "ModelPlayback.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <utility>

NAMESPACE_START

namespace {
SceneNode::Id nextNodeId() {
    static std::atomic<SceneNode::Id> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}
}

SceneNode::SceneNode(const std::string& name) : id_(nextNodeId()), name_(name) {}
SceneNode::~SceneNode() = default;

std::optional<glm::vec3> SceneNode::worldLightDirection() const {
    if (!light_ || light_->type == LightType::Point) return {};
    const auto axis = glm::dmat3(transform_.worldMatrix()) * glm::dvec3(light_->direction);
    const auto length = glm::length(axis);
    if (!(length > 0.) || !std::isfinite(length)) return {};
    return glm::vec3(axis / length);
}

void SceneNode::markMotionDiscontinuity() {
    ++motionGeneration_;
    for (const auto& child : children_) child->markMotionDiscontinuity();
}

void SceneNode::addMesh(std::unique_ptr<Mesh> mesh) {
    if (!mesh) return;
    mesh->slotId_ = nextSlot_++;
    meshes_.push_back(std::move(mesh));
}

namespace {
template<typename Slots>
auto locateMesh(Slots& slots, Mesh::SlotId id) {
    return std::find_if(slots.begin(), slots.end(),
        [id](const auto& mesh) { return mesh->slotId() == id; });
}
}

Mesh* SceneNode::findMesh(Mesh::SlotId id) const {
    const auto found = locateMesh(meshes_, id);
    return found == meshes_.end() ? nullptr : found->get();
}

bool SceneNode::swapMeshes(Mesh::SlotId a, Mesh::SlotId b) {
    auto first = locateMesh(meshes_, a);
    auto second = locateMesh(meshes_, b);
    if (first == meshes_.end() || second == meshes_.end() || first == second) return false;
    std::iter_swap(first, second);
    return true;
}

bool SceneNode::removeMesh(Mesh::SlotId id) {
    auto found = locateMesh(meshes_, id);
    if (found == meshes_.end()) return false;
    meshes_.erase(found);
    return true;
}

void SceneNode::linkChild(std::unique_ptr<SceneNode>&& child) {
    children_.push_back(std::move(child));
    children_.back()->parent_ = this;
}

std::unique_ptr<SceneNode> SceneNode::unlinkChild(SceneNode* child) {
    const auto found = std::find_if(children_.begin(), children_.end(),
        [child](const auto& entry) { return entry.get() == child; });
    if (found == children_.end()) return {};
    auto detached = std::move(*found);
    children_.erase(found);
    detached->parent_ = nullptr;
    return detached;
}

NAMESPACE_END
