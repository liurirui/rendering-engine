#pragma once

#include <Engine/Renderer/RenderFrameOptions.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <glm/glm.hpp>

struct GLFWwindow;

namespace realtimerenderingengine {

class AssetManager;
class Renderer;
class Scene;
struct CameraView;
class SceneNode;
class Mesh;

struct MaterialTextureAction {
    const char* label = nullptr;
    // Borrowed for the duration of EditorUI::draw().
    Mesh* mesh = nullptr;
};

// 编辑器 UI 负责开发期控制和操作，但不拥有 Engine 资源或渲染对象的生命周期；
// 资源和渲染对象仍由 AssetManager、Scene 和 Renderer 管理。
class EditorUI {
public:
    EditorUI() = default;
    ~EditorUI();
    EditorUI(const EditorUI&) = delete;
    EditorUI& operator=(const EditorUI&) = delete;

    bool initialize(GLFWwindow* window, const char* glslVersion);
    void beginFrame();
    void draw(Renderer& renderer, Scene& scene, AssetManager& assetManager,
        const CameraView* displayedView, bool cameraIsLooking,
        RenderFrameOptions& frameOptions, std::uint32_t sceneSamples,
        const MaterialTextureAction& textureAction = {}, SceneSampleFallback sampleFallback = SceneSampleFallback::None);
    void render();
    void shutdown();

private:
    enum class GizmoOperation {
        Select,
        Translate,
        Rotate,
        Scale
    };

    void drawHierarchyNode(SceneNode& object, SceneNode*& selectedObject, Mesh*& selectedMesh);
    bool drawTransformGizmo(SceneNode& object, const Mesh* mesh, const CameraView& view,
        const glm::vec2& viewportSize);
    void applyGizmoDelta(SceneNode& object, const CameraView& view, const glm::vec2& viewportSize,
        const glm::vec2& mousePosition);

    bool initialized_ = false;
    bool showDemoWindow_ = false;
    bool showAuxiliaryWindow_ = false;
    bool openModelDialog_ = false;
    bool openTextureDialog_ = false;
    std::uint64_t selectionSceneId_ = 0;
    std::uint64_t selectedNodeId_ = 0;
    std::optional<std::size_t> selectedMeshIndex_;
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
