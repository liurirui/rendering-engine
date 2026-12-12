#pragma once

#include "Transform.h"
#include <Scene/Mesh.h>
#include <Base/FogMedium.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

NAMESPACE_START

class Scene;
class ModelPlayback;

class SceneNode final {
public:
    using Id = std::uint64_t;

    explicit SceneNode(const std::string& name = "SceneNode");
    ~SceneNode();

    SceneNode(const SceneNode&) = delete;
    SceneNode& operator=(const SceneNode&) = delete;

    Id getId() const { return id_; }
    const std::string& GetName() const { return name_; }
    void SetName(const std::string& name) { name_ = name; }
    Transform& getTransform() { return transform_; }
    const Transform& getTransform() const { return transform_; }
    // 瞬移或动画跳转时调用一次，使当前子树内各实例的旧姿态失效。
    void markMotionDiscontinuity();
    std::uint64_t motionGeneration() const { return motionGeneration_; }

    const std::vector<std::unique_ptr<Mesh>>& getMeshes() const { return meshes_; }
    const std::vector<std::unique_ptr<SceneNode>>& getChildren() const { return children_; }
    SceneNode* getParent() const { return parent_; }
    const std::optional<FogMedium>& getFogMedium() const { return fogMedium_; }
    void setFogMedium(std::optional<FogMedium> medium) { fogMedium_ = medium; }
    // 槽号按挂入顺序分配，在节点存活期间不复用。移除后旧目标立即失效。
    void addMesh(std::unique_ptr<Mesh> mesh);
    Mesh* findMesh(Mesh::SlotId id) const;
    bool swapMeshes(Mesh::SlotId a, Mesh::SlotId b);
    bool removeMesh(Mesh::SlotId id);

    bool isVisibleSelf() const { return visible_; }
    void setVisible(bool visible) { visible_ = visible; }

private:
    friend class Scene;
    void linkChild(std::unique_ptr<SceneNode>&& child);
    std::unique_ptr<SceneNode> unlinkChild(SceneNode* child);

    const Id id_;
    std::uint64_t motionGeneration_ = 0;
    std::string name_;
    Transform transform_;
    // 模型源节点的归属随实例化确定。只有模型实例根持有播放器。
    Id modelRoot_ = 0;
    std::size_t modelNode_ = 0;
    std::unique_ptr<ModelPlayback> modelPlayback_;
    Mesh::SlotId nextSlot_ = 0;
    std::vector<std::unique_ptr<Mesh>> meshes_;
    std::vector<std::unique_ptr<SceneNode>> children_;
    std::optional<FogMedium> fogMedium_;
    SceneNode* parent_ = nullptr;
    bool sceneRoot_ = false;
    bool visible_ = true;
};

NAMESPACE_END
