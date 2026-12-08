#pragma once

#include <Engine/Renderer/RenderFrameOptions.h>

#include <glm/glm.hpp>

struct GLFWwindow;

namespace realtimerenderingengine {

class AssetManager;
class Renderer;
class Scene;
class Camera;
class GameObject;
class Mesh;

struct MaterialTextureAction {
    const char* label = nullptr;
    Mesh* mesh = nullptr;
};

// 编辑器 UI 负责开发期控制和操作，但不拥有 Engine 资源或渲染对象的生命周期；
// 资源和渲染对象仍由 AssetManager、Scene 和 Renderer 管理。
class EditorUI {
public:
    bool initialize(GLFWwindow* window, const char* glslVersion);
    void beginFrame();
    void draw(Renderer& renderer, Scene& scene, AssetManager& assetManager,
        Camera& camera, int viewportWidth, int viewportHeight, bool cameraIsLooking,
        RenderFrameOptions& frameOptions, float& exposure,
        const MaterialTextureAction& textureAction = {});
    void render();
    void shutdown();

private:
    enum class GizmoOperation {
        Select,
        Translate,
        Rotate,
        Scale
    };

    void drawHierarchyNode(GameObject* object);
    bool drawTransformGizmo(const Camera& camera, int viewportWidth, int viewportHeight);
    void applyGizmoDelta(const Camera& camera, int viewportWidth, int viewportHeight,
        const glm::vec2& mousePosition);

    bool initialized_ = false;
    bool showDemoWindow_ = false;
    bool showAuxiliaryWindow_ = false;
    bool openModelDialog_ = false;
    bool openTextureDialog_ = false;
    GameObject* selectedObject_ = nullptr;
    Mesh* selectedMesh_ = nullptr;
    GizmoOperation gizmoOperation_ = GizmoOperation::Select;
    int activeGizmoAxis_ = -1;
    glm::vec2 gizmoDragStartMouse_ = glm::vec2(0.0f);
    glm::vec2 gizmoDragAxisScreen_ = glm::vec2(1.0f, 0.0f);
    glm::vec3 gizmoPivot_ = glm::vec3(0.0f);
    glm::vec3 gizmoAxisWorld_ = glm::vec3(1.0f, 0.0f, 0.0f);
    glm::vec3 gizmoDragStartPosition_ = glm::vec3(0.0f);
    glm::vec3 gizmoDragStartRotation_ = glm::vec3(0.0f);
    glm::vec3 gizmoDragStartScale_ = glm::vec3(1.0f);
    glm::vec3 gizmoRotationStartVector_ = glm::vec3(1.0f, 0.0f, 0.0f);
    glm::vec3 gizmoRotationPlaneNormal_ = glm::vec3(1.0f, 0.0f, 0.0f);
    float gizmoWorldPerPixel_ = 0.0f;
};

} // namespace realtimerenderingengine
