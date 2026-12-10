#include "SceneNode.h"

#include <algorithm>
#include <atomic>
#include <utility>

NAMESPACE_START

namespace {
SceneNode::Id nextNodeId() {
    static std::atomic<SceneNode::Id> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}
}

SceneNode::SceneNode(const std::string& name) : id_(nextNodeId()), name_(name) {}

void SceneNode::markMotionDiscontinuity() {
    ++motionGeneration_;
    for (const auto& child : children_) child->markMotionDiscontinuity();
}

void SceneNode::addMesh(std::unique_ptr<Mesh> mesh) {
    if (!mesh) return;
    meshes_.push_back(std::move(mesh));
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
