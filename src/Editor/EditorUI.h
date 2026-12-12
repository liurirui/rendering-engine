#pragma once

#include <Engine/Renderer/RenderFrameOptions.h>
#include "MaterialInspector.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <glm/glm.hpp>

struct GLFWwindow;

namespace realtimerenderingengine {

class AssetManager;
class Renderer;
class Scene;
struct CameraView;
struct RenderedFrame;
class SceneNode;
class Mesh;

// 每帧由宿主提供进度，编辑器只写回本帧操作。
struct ModelImportAction {
    std::string status;
    bool busy = false;
    bool retryable = false;
    std::string selectedPath;
    bool cancel = false;
    bool retry = false;
};

struct MaterialTextureAction {
    const char* label = nullptr;
    std::optional<MaterialTarget> target;
};

enum class EditorDisplayContent { Scene, TemporalDiagnostic, FroxelSlice, None };

struct EditorPresentation {
    EditorDisplayContent content = EditorDisplayContent::None;
    bool dither = false;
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
        const RenderedFrame& frame, const EditorPresentation& presentation, bool cameraIsLooking,
        RenderFrameOptions& frameOptions, ModelImportAction& modelAction, EditHistory& history,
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

    void drawVolumes(RenderFrameOptions& options, const RenderedFrame& frame, const EditorPresentation& presentation);
    void drawHierarchyNode(SceneNode& object, SceneNode*& selectedObject, Mesh*& selectedMesh);
    bool drawTransformGizmo(SceneNode& object, const Mesh* mesh, const CameraView& view,
        const glm::vec2& viewportSize);
    void applyGizmoDelta(SceneNode& object, const CameraView& view, const glm::vec2& viewportSize,
        const glm::vec2& mousePosition);

    bool initialized_ = false;
    bool showDemoWindow_ = false;
    bool showAuxiliaryWindow_ = false;
    bool showVolumes_ = false;
    std::size_t selectedVolume_ = 0;
    char volumePath_[260] = "volume.profile";
    std::string volumeFileStatus_;
    bool openModelDialog_ = false;
    bool openTextureDialog_ = false;
    MaterialInspector inspector_;
    std::optional<MaterialTarget> floorTarget_;
    std::optional<ClusterLightMetrics> clusterLightSample_;
    struct ReflectionSample {
        std::optional<ScreenSpaceReflectionMetrics> counts;
        bool composited = false;
    };
    std::optional<ReflectionSample> reflectionSample_;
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

} // 命名空间 realtimerenderingengine 结束
