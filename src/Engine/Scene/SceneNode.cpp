#include "SceneNode.h"

#include <algorithm>

NAMESPACE_START

SceneNode::~SceneNode() {
    for (auto* mesh : meshes_) delete mesh;
    for (auto* child : children_) delete child;
}

void SceneNode::addMesh(std::unique_ptr<Mesh> mesh) {
    if (!mesh) return;
    meshes_.push_back(mesh.get());
    mesh.release();
}

void SceneNode::linkChild(SceneNode* child) {
    children_.push_back(child);
    child->parent_ = this;
}

void SceneNode::unlinkChild(SceneNode* child) {
    const auto found = std::find(children_.begin(), children_.end(), child);
    if (found == children_.end()) return;
    children_.erase(found);
    child->parent_ = nullptr;
}

NAMESPACE_END
