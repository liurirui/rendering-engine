#pragma once

#include <Engine/Renderer/RenderFrameOptions.h>
#include "MaterialInspector.h"
#include "MeshInspector.h"
#include <Application/ProjectDocument.h>
#include <Application/ProjectInteraction.h>
#include <Application/WorkbenchInput.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_set>
#include <glm/glm.hpp>

namespace realtimerenderingengine {

class AssetManager;
class Renderer;
class Scene;
struct Bounds;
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

struct EditorPresentation {
    EditorDisplayContent content = EditorDisplayContent::None;
    bool dither = false;
    WorkspaceLayout layout;
};

struct EditorWindowControls {
    ViewerPresentationSettings& requested;
    ViewerWindowStatus applied;
    bool resetCamera = false;
};

// 编辑器 UI 负责开发期控制和操作，但不拥有 Engine 资源或渲染对象的生命周期；
// 资源和渲染对象仍由 AssetManager、Scene 和 Renderer 管理。
class EditorUI {
public:
    EditorUI() = default;
    EditorUI(const EditorUI&) = delete;
    EditorUI& operator=(const EditorUI&) = delete;

    bool dragging(ProjectDocument& document) const;
    bool workspaceActions(Workspace& workspace, const ViewerWindowStatus& window, const WorkbenchActions& actions);
    void interact(Scene& scene, ProjectDocument& document, const PresentedViewport* previous, const WorkbenchActions& actions);
    void workspaceKeys(Workspace& workspace, const ViewerWindowStatus& window);
    std::uint64_t selectedNodeId() const { return selectedNodeId_; }
    std::optional<std::uint32_t> selectedFace() const { return selectedFace_; }
    // 材质展台可将选中槽的现有检查器放到工作台首屏。
    void selectNode(const Scene& scene, std::uint64_t id, bool materialFirst = false);

    // 在推进本帧场景和相机前处理上次呈现的视口。过期、未呈现或只读画面传空。
    void interact(Scene& scene, ProjectDocument& document, const PresentedViewport* previous, bool cameraIsLooking);

    // 在宿主已开始的 ImGui 帧内构造面板和绘制数据。
    void draw(Renderer& renderer, Scene& scene, AssetManager& assetManager,
        const RenderedFrame& frame, const EditorPresentation& presentation,
        RenderFrameOptions& frameOptions, ModelImportAction& modelAction, ProjectDocument& document,
        MaterialTextures& textures, const MaterialTextureAction& textureAction = {},
        EditorWindowControls* windowControls = nullptr, ProjectInteraction* project = nullptr, Workspace* workspace = nullptr);

private:
    using GizmoOperation = TransformTool;
    WorkbenchInput pointerInput_;
    WorkbenchKey historyKey_ = WorkbenchKey::None;

    void drawVolumes(RenderFrameOptions& options, const RenderedFrame& frame, const EditorPresentation& presentation);
    void drawHierarchyNode(SceneNode& object, SceneNode*& selectedObject, Mesh*& selectedMesh,
        ProjectDocument& document, bool filtered = false);
    char search_[128]{};
    std::unordered_set<std::uint64_t> matchingNodes_;
    bool transformGizmo(SceneNode& object, const Bounds& selectionBounds, const CameraView& view,
        const WorkspaceRect& image, float uiScale, ProjectDocument* input);
    void applyGizmoDelta(SceneNode& object, const CameraView& view, const glm::vec2& viewportSize,
        const glm::vec2& mousePosition);

    struct PanelContext;
    void drawFiles(PanelContext& ui);
    void drawToolbar(PanelContext& ui);
    void showPanel(Workspace& workspace, WorkspacePanel panel, bool temporary);
    void drawLayoutMenu(Workspace& workspace, bool compact);
    void drawInspector(PanelContext& ui);
    void drawAssets(PanelContext& ui);
    void drawStatus(PanelContext& ui);
    void drawPanel(PanelContext& ui, WorkspacePanel panel);
    void drawGroup(PanelContext& ui, class WorkspaceDock& dock, DockRegion region, WorkspaceRect rect);
    void drawWorkspace(PanelContext& ui);
    void drawEnvironment(RenderFrameOptions& options, const RenderedFrame& frame, const EditorPresentation& presentation);
    void drawWindowControls(EditorWindowControls* controls);
    void drawRendering(RenderFrameOptions& options, const RenderedFrame& frame, bool presented,
        EditorWindowControls* windowControls, Renderer& renderer);
    void drawLighting(RenderFrameOptions& options, const RenderedFrame& frame, Renderer& renderer);
    void drawPostProcessing(RenderFrameOptions& options, const RenderedFrame& frame);
    void drawConsole();

    WorkspacePanel temporaryPanel_ = WorkspacePanel::Inspector;
    std::string consoleTail_;
    double nextLogRefresh_ = 0.;
    std::size_t selectedVolume_ = 0;
    char volumePath_[260] = "volume.profile";
    std::string volumeFileStatus_;
    bool openModelDialog_ = false;
    bool materialFirst_ = false;
    MaterialInspector inspector_;
    MeshInspector meshInspector_;
    std::optional<ClusterLightMetrics> clusterLightSample_;
    struct ReflectionSample {
        std::optional<ScreenSpaceReflectionMetrics> counts;
        bool composited = false;
    };
    std::optional<ReflectionSample> reflectionSample_;
    std::uint64_t selectionSceneId_ = 0;
    std::uint64_t selectedNodeId_ = 0;
    std::optional<Mesh::SlotId> selectedMeshSlot_;
    // 面号属于原始拓扑和当前级别。仅重算法线或切线不会改变选择。
    std::optional<std::uint32_t> selectedFace_;
    MeshTarget faceTarget_;
    std::size_t faceLod_ = 0;
    std::optional<MeshRange> faceRange_;
    GizmoOperation gizmoOperation_ = GizmoOperation::Select;
    bool cancelLightingDrag_ = false;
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
