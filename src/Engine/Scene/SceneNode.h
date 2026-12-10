#pragma once

#include "Transform.h"
#include <Scene/Mesh.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

NAMESPACE_START

class Scene;

class SceneNode final {
public:
    using Id = std::uint64_t;

    explicit SceneNode(const std::string& name = "SceneNode");

    SceneNode(const SceneNode&) = delete;
    SceneNode& operator=(const SceneNode&) = delete;

    Id getId() const { return id_; }
    const std::string& GetName() const { return name_; }
    void SetName(const std::string& name) { name_ = name; }
    Transform& getTransform() { return transform_; }
    const Transform& getTransform() const { return transform_; }

    const std::vector<std::unique_ptr<Mesh>>& getMeshes() const { return meshes_; }
    const std::vector<std::unique_ptr<SceneNode>>& getChildren() const { return children_; }
    SceneNode* getParent() const { return parent_; }
    // Mesh slots are append-only; extracted instance keys use the slot within this node.
    void addMesh(std::unique_ptr<Mesh> mesh);

    bool isVisibleSelf() const { return visible_; }
    void setVisible(bool visible) { visible_ = visible; }

private:
    friend class Scene;
    void linkChild(std::unique_ptr<SceneNode>&& child);
    std::unique_ptr<SceneNode> unlinkChild(SceneNode* child);

    const Id id_;
    std::string name_;
    Transform transform_;
    std::vector<std::unique_ptr<Mesh>> meshes_;
    std::vector<std::unique_ptr<SceneNode>> children_;
    SceneNode* parent_ = nullptr;
    bool sceneRoot_ = false;
    bool visible_ = true;
};

NAMESPACE_END
