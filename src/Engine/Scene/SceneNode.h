#pragma once

#include "Transform.h"
#include <Scene/Mesh.h>
#include <Base/FogMedium.h>
#include <Base/Light.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

NAMESPACE_START

class Scene;
class ModelPlayback;

// 灯的位置就是节点原点。方向从灯指向受光区，按世界矩阵的线性部分变换后归一化。
// 范围按世界米计算，锥角为度。模型缩放不改变范围、角度或强度。
struct SceneLight {
    LightType type = LightType::Point;
    bool enabled = true;
    glm::vec3 color{1.f};
    float intensity = 1.f;
    glm::vec3 direction{0.f, 0.f, -1.f};
    float range = 8.f;
    LocalLightAttenuationModel attenuationModel = LocalLightAttenuationModel::Legacy;
    glm::vec3 attenuation{1.f, .09f, .032f};
    float innerAngle = 20.f;
    float outerAngle = 28.f;
    bool castShadows = false;
    DirectionalShadowSettings directionalShadow;
};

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
    // 模型导入时的实例边界，静态和带动画的模型都具备，和播放器的存在无关。
    bool isModelInstanceRoot() const { return modelInstanceRoot_; }
    std::optional<SceneLight>& getLight() { return light_; }
    const std::optional<SceneLight>& getLight() const { return light_; }
    void setLight(std::optional<SceneLight> light) { light_ = light; }
    // 读取已同步世界矩阵。没有有效照射方向时返回空值，点光无需方向。
    std::optional<glm::vec3> worldLightDirection() const;
    const std::optional<FogMedium>& getFogMedium() const { return fogMedium_; }
    void setFogMedium(std::optional<FogMedium> medium) { fogMedium_ = medium; }
    // 槽号按挂入顺序分配，在节点存活期间不复用。移除后旧目标立即失效。
    void addMesh(std::unique_ptr<Mesh> mesh);
    Mesh* findMesh(Mesh::SlotId id) const;
    bool swapMeshes(Mesh::SlotId a, Mesh::SlotId b);
    bool removeMesh(Mesh::SlotId id);

    bool isVisibleSelf() const { return visible_; }
    void setVisible(bool visible) { visible_ = visible; }
    // 只控制本节点的射线拾取和视口框选，不影响子节点、渲染或层级面板选择。
    bool isPickable() const { return pickable_; }
    void setPickable(bool pickable) { pickable_ = pickable; }

private:
    friend class Scene;
    void linkChild(std::unique_ptr<SceneNode>&& child);
    std::unique_ptr<SceneNode> unlinkChild(SceneNode* child);

    const Id id_;
    std::uint64_t motionGeneration_ = 0;
    std::string name_;
    Transform transform_;
    // 模型源节点的归属随实例化确定。只有模型实例根持有播放器。
    bool modelInstanceRoot_ = false;
    Id modelRoot_ = 0;
    std::size_t modelNode_ = 0;
    std::unique_ptr<ModelPlayback> modelPlayback_;
    Mesh::SlotId nextSlot_ = 0;
    std::vector<std::unique_ptr<Mesh>> meshes_;
    std::vector<std::unique_ptr<SceneNode>> children_;
    std::optional<FogMedium> fogMedium_;
    std::optional<SceneLight> light_;
    SceneNode* parent_ = nullptr;
    bool sceneRoot_ = false;
    bool visible_ = true;
    bool pickable_ = true;
};

NAMESPACE_END
