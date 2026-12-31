#pragma once

#include <Engine/Renderer/RenderFrameOptions.h>
#include "MaterialInspector.h"
#include "MeshInspector.h"
#include <Application/ProjectDocument.h>
#include <Application/ProjectInteraction.h>
#include <Application/WorkbenchInput.h>
#include <Application/WorkbenchSelection.h>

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

class ViewerProfiler;
struct ViewerMemory;
struct ViewerGraph;

struct EditorWindowControls {
    ViewerPresentationSettings& requested;
    ViewerWindowStatus applied;
    bool resetCamera = false;
    // 只借用当前界面帧；重置由宿主同步清除异步查询的历史。
    ViewerProfiler* profiler = nullptr;
    const ViewerMemory* memory = nullptr;
    ViewerGraph* graph = nullptr;
    bool inspectGraph = false;
    bool sampleMemory = false;
    bool setMemoryBaseline = false;
    bool resetProfiler = false;
    bool sampleProfiler = false; // 面板实际可见时请求下一帧的设备统计。
};

// 编辑器 UI 负责开发期控制和操作，但不拥有 Engine 资源或渲染对象的生命周期；
// 资源和渲染对象仍由 AssetManager、Scene 和 Renderer 管理。
class EditorUI {
public:
    // 面板只提交请求、显示上次采样。宿主在命令提交后写回，切换项目时清空。
    struct Measurements {
        bool requestClusters = false;
        std::optional<ClusterLightMetrics> clusters;
        bool reflectionsMeasured = false;
        std::optional<ScreenSpaceReflectionMetrics> reflections;
    } measurements;

    EditorUI() = default;
    EditorUI(const EditorUI&) = delete;
    EditorUI& operator=(const EditorUI&) = delete;

    bool dragging(ProjectDocument& document) const;
    bool workspaceActions(Workspace& workspace, const ViewerWindowStatus& window, const WorkbenchActions& actions,
        bool frozenGraph = false);
    // 在推进本帧场景和相机前处理上次呈现的视口。过期、未呈现或只读画面传空。
    void interact(Scene& scene, ProjectDocument& document, const PresentedViewport* previous, const WorkbenchActions& actions);
    const WorkbenchSelection& selection() const { return selection_; }
    std::uint64_t selectedNodeId() const { return selection_.primary().node; }
    bool applyFocus(Scene& scene, Camera& camera, const WorkspaceLayout& layout);
    std::optional<std::uint32_t> selectedFace() const { return face_.index; }
    // 只影响视口点选。关闭时退出当前面选择，检查器仍可显式指定要编辑的面。
    void setFacePicking(bool enabled);
    // 材质展台可将选中槽的现有检查器放到工作台首屏。
    void selectNode(const Scene& scene, std::uint64_t id, bool materialFirst = false);

    // 在宿主已开始的 ImGui 帧内构造面板和绘制数据。
    void draw(Renderer& renderer, Scene& scene, AssetManager& assetManager,
        const RenderedFrame& frame, const EditorPresentation& presentation,
        RenderFrameOptions& frameOptions, ModelImportAction& modelAction, ProjectDocument& document,
        MaterialTextures& textures, const MaterialTextureAction& textureAction = {},
        EditorWindowControls* windowControls = nullptr, ProjectInteraction* project = nullptr, Workspace* workspace = nullptr);

private:
    using GizmoOperation = TransformTool;
    WorkbenchInput pointerInput_;
    WorkbenchKey editKey_ = WorkbenchKey::None;

    void drawVolumes(RenderFrameOptions& options, const RenderedFrame& frame, const EditorPresentation& presentation);
    void drawHierarchyNode(Scene& scene, SceneNode& object,
        ProjectDocument& document, bool filtered = false);
    char search_[128]{};
    std::unordered_set<std::uint64_t> matchingNodes_;
    // 输入使用用户实际看到的上一帧，叠加层使用本帧的稳定投影和可见区域。
    void interactViewport(Scene& scene, ProjectDocument& document, const PresentedViewport& previous,
        const WorkbenchActions& actions);
    void drawViewportOverlay(Scene& scene, Mesh* selectedMesh, const CameraView& view, const WorkspaceLayout& layout);
    bool transformGizmo(const Scene& scene, const Bounds& selectionBounds, const CameraView& view,
        const WorkspaceRect& image, float uiScale, ProjectDocument* input);
    bool applyGizmoDelta(ProjectTransforms& transforms, const CameraView& view, const glm::vec2& viewportSize,
        const glm::vec2& mousePosition);

    bool memoryPage_ = false;
    struct PanelContext;
    void clearSelection();
    void notifyObjectChange(const char* message);
    bool canDeleteSelection(const PanelContext& ui) const;
    void deleteSelection(PanelContext& ui);
    void drawFiles(PanelContext& ui);
    void drawObjectMenu(PanelContext& ui);
    bool keepWorld_ = true;
    bool includeDescendants_ = false;
    std::uint64_t objectScene_ = 0;
    std::vector<SelectionItem> objectTargets_;
    std::unordered_set<std::uint64_t> revealParents_;
    void drawToolbar(PanelContext& ui);
    void showPanel(Workspace& workspace, WorkspacePanel panel, bool temporary);
    void drawLayoutMenu(Workspace& workspace, bool compact);
    void drawInspector(PanelContext& ui);
    void drawAssets(PanelContext& ui);
    void updateAssetDrag(Scene& scene, ProjectDocument& document, const PresentedViewport* previous, bool cancel);
    std::optional<AssetDrag> assetDrag_;
    WorkspaceRect materialSlotRect_;
    glm::vec2 assetOrigin_{};
    bool assetMoved_ = false;
    bool ignoreAssetClick_ = false;
    const char* dropMessage_ = nullptr;
    double dropMessageUntil_ = 0.;
    void drawStatus(PanelContext& ui);
    void drawPanel(PanelContext& ui, WorkspacePanel panel);
    void drawGroup(PanelContext& ui, class WorkspaceDock& dock, DockRegion region, WorkspaceRect rect);
    void drawWorkspace(PanelContext& ui);
    void drawEnvironment(RenderFrameOptions& options, const RenderedFrame& frame, const EditorPresentation& presentation);
    void drawWindowControls(EditorWindowControls* controls);
    void drawRendering(RenderFrameOptions& options, const RenderedFrame& frame, bool presented,
        EditorWindowControls* windowControls);
    void drawLighting(RenderFrameOptions& options, const RenderedFrame& frame);
    void drawPostProcessing(RenderFrameOptions& options, const RenderedFrame& frame);
    void drawConsole();
    void drawProfiler(PanelContext& ui);
    void drawGraph(PanelContext& ui);

    bool previousCompact_ = false;
    WorkspacePanel temporaryPanel_ = WorkspacePanel::Inspector;
    std::string consoleTail_;
    double nextLogRefresh_ = 0.;
    std::size_t selectedVolume_ = 0;
    struct EmitterDraft {
        std::uint64_t scene = 0;
        SceneNode::Id node = 0;
        std::weak_ptr<const ParticleSource> source;
        ParticleEmitter value;
        char atlas[512]{};
        bool rejected = false;
    } emitter_;
    void drawParticles(Scene& scene, ProjectDocument& document, const CameraView& view);
    void drawEffectInspector(Scene& scene, ProjectDocument& document, SceneNode& node, bool pinned);
    void drawEmitter(Scene& scene, ProjectDocument& document, SceneNode::Id id, const ParticleSource& source);
    WeatherControls weatherDraft_;
    SceneNode::Id editingWeather_ = 0;
    char volumePath_[260] = "volume.profile";
    std::string volumeFileStatus_;
    bool openModelDialog_ = false;
    bool materialFirst_ = false;
    SelectionItem locatedSlot_;
    MaterialInspector inspector_;
    MeshInspector meshInspector_;
    WorkbenchSelection selection_;
    bool focusRequested_ = false;
    bool facePicking_ = false;
    // 面号属于原始拓扑和当前级别。仅重算法线或切线不会改变选择。
    struct FaceSelection {
        std::optional<std::uint32_t> index;
        MeshTarget target;
        std::size_t lod = 0;
        std::optional<MeshRange> range;
        void validate(Scene& scene, Mesh* mesh);
    } face_, lockedFace_;
    struct BoxDrag {
        WorkbenchSelection before;
        FaceSelection face, lockedFace;
        PresentedViewport view;
        WorkbenchInput press;
        bool moved = false;
    };
    std::optional<BoxDrag> box_;
    void choose(Scene& scene, SelectionItem item, SelectionScope scope = SelectionScope::Exact);
    GizmoOperation gizmoOperation_ = GizmoOperation::Select;
    bool cancelInspectorDrag_ = false;
    bool cancelEffectDrag_ = false;
    unsigned effectPopup_ = 0;
    int activeGizmoAxis_ = -1;
    glm::vec2 gizmoDragStartMouse_ = glm::vec2(0.0f);
    glm::vec2 gizmoDragAxisScreen_ = glm::vec2(1.0f, 0.0f);
    glm::vec3 gizmoAxisWorld_ = glm::vec3(1.0f, 0.0f, 0.0f);
    TransformAxisSpace space_ = TransformAxisSpace::World;
    bool snap_ = false;
    bool transformRejected_ = false;
    glm::vec3 dragPivot_{};
    glm::vec3 gizmoRotationStartVector_ = glm::vec3(1.0f, 0.0f, 0.0f);
    glm::vec3 gizmoRotationPlaneNormal_ = glm::vec3(1.0f, 0.0f, 0.0f);
    float gizmoWorldPerPixel_ = 0.0f;
};

} // 命名空间 realtimerenderingengine 结束
