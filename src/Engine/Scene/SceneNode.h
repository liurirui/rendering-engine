#pragma once

#include "Transform.h"
#include <Base/Mesh.h>
#include <memory>
#include <string>
#include <vector>

NAMESPACE_START

class Model;
class Scene;

class SceneNode {
public:
    explicit SceneNode(const std::string& name = "SceneNode") : name_(name) {}
    ~SceneNode();

    SceneNode(const SceneNode&) = delete;
    SceneNode& operator=(const SceneNode&) = delete;

    const std::string& GetName() const { return name_; }
    void SetName(const std::string& name) { name_ = name; }
    Transform& getTransform() { return transform_; }
    const Transform& getTransform() const { return transform_; }

    const std::vector<Mesh*>& getMeshes() const { return meshes_; }
    const std::vector<SceneNode*>& getChildren() const { return children_; }
    SceneNode* getParent() const { return parent_; }
    void addMesh(std::unique_ptr<Mesh> mesh);

    bool isVisibleSelf() const { return visible_; }
    void setVisible(bool visible) { visible_ = visible; }

private:
    friend class Model;
    friend class Scene;
    void linkChild(SceneNode* child);
    void unlinkChild(SceneNode* child);

    std::string name_;
    Transform transform_;
    std::vector<Mesh*> meshes_;
    std::vector<SceneNode*> children_;
    SceneNode* parent_ = nullptr;
    bool sceneRoot_ = false;
    bool visible_ = true;
};

NAMESPACE_END
