#pragma once

#include "ViewerPresentation.h"
#include <array>
#include <filesystem>
#include <set>
#include <vector>
#include <Base/Camera.h>
#include <Renderer/RenderFrameOptions.h>

namespace realtimerenderingengine {

enum class WorkspacePanel { Hierarchy, Inspector, Environment, Rendering, Assets, Imports, Console, Profiler, Graph };
enum class DockRegion { Left, Right, Bottom };
enum class WorkspaceMode { Edit, Debug, Presentation };
inline constexpr std::array workspaceModes{WorkspaceMode::Edit, WorkspaceMode::Debug, WorkspaceMode::Presentation};
inline constexpr std::array dockRegions{DockRegion::Left, DockRegion::Right, DockRegion::Bottom};
inline constexpr std::array workspacePanels{WorkspacePanel::Hierarchy, WorkspacePanel::Inspector,
    WorkspacePanel::Environment, WorkspacePanel::Rendering, WorkspacePanel::Assets, WorkspacePanel::Imports,
    WorkspacePanel::Console, WorkspacePanel::Profiler, WorkspacePanel::Graph};

// 显示名称可以翻译。配置和 ImGui 窗口始终按固定标识关联面板。
const char* panelKey(WorkspacePanel panel);

struct PanelGroup {
    std::vector<WorkspacePanel> tabs;
    WorkspacePanel active = WorkspacePanel::Hierarchy;
    bool collapsed = false;
    // 相对整个逻辑客户区，零表示随窗口使用默认宽度或高度。
    double ratio = 0.;
};

struct WorkspaceLayout;

class Workspace {
public:
    Workspace();
    WorkspaceMode mode() const { return mode_; }
    void switchMode(WorkspaceMode mode);
    bool dismissLayer();
    void toggleMaximized() { temporaryOpen = false; maximized = !maximized; }
    const PanelGroup& group(DockRegion region) const;
    DockRegion regionOf(WorkspacePanel panel) const;
    bool hidden(WorkspacePanel panel) const;
    void activate(WorkspacePanel panel);
    void hide(WorkspacePanel panel);
    void collapse(DockRegion region, bool collapsed);
    void resize(DockRegion region, double ratio);
    // 插入位置取移动前的标签序号，超出范围追加到末尾。
    void dock(WorkspacePanel panel, DockRegion region, std::size_t position = SIZE_MAX);
    void reset();
    WorkspaceLayout layout(const ViewerWindowStatus& window, bool workbench = true) const;

    // 配置仅包含面板布局。临时覆盖与最大化不落盘，不产生项目编辑。
    bool load(const std::filesystem::path& file);
    bool save(const std::filesystem::path& file) const;
    bool recovered() const { return recovered_; }
    bool temporaryOpen = false;
    bool maximized = false;
    bool showPresentationStats = true;

private:
    struct Profile {
        std::array<PanelGroup, 3> groups;
        std::set<WorkspacePanel> hidden;
    };
    std::array<Profile, 3> profiles_;
    WorkspaceMode mode_ = WorkspaceMode::Edit;
    WorkspaceMode returnMode_ = WorkspaceMode::Edit;
    bool recovered_ = false;
    PanelGroup& editGroup(DockRegion region);
    void repairActive(DockRegion region);
    Profile& current() { return profiles_[static_cast<unsigned>(mode_)]; }
};

// 坐标均从客户区左上角起算，左闭右开。图像边界之外（含留黑）不属于场景。
struct WorkspaceRect {
    glm::ivec2 origin{0};
    glm::ivec2 size{0};
    bool contains(glm::vec2 position) const;
    bool operator==(const WorkspaceRect& other) const {
        return origin == other.origin && size == other.size;
    }
};

struct WorkspaceLayout {
    glm::ivec2 logical{0};
    glm::ivec2 framebuffer{0};
    // 除 pixels 外，矩形与鼠标都使用 GLFW 窗口坐标。仅将布局常量换算到窗口单位。
    float uiScale = 1.f;
    int units(int logicalPixels) const;
    // 只看可用尺寸，不看 M。菜单请求面板会先退出最大化。
    bool needsTemporaryPanels() const { return logical.x <= units(1050) || logical.y < units(440); }
    bool compact = false;
    bool presentation = false;
    WorkspaceRect image;
    WorkspaceRect pixels;
    // 临时侧栏覆盖图像左侧。投影仍使用整幅 image，命中和叠加只使用 visible。
    WorkspaceRect temporary, visible;
    WorkspaceRect left, right, bottom, header, toolbar, status;

    static WorkspaceLayout arrange(const ViewerWindowStatus& window, bool workbench, bool temporaryOpen = false);
    // 两条边分别取整，防止分数缩放时相邻区域重叠或出现缝隙。
    void setImage(WorkspaceRect rect);
    std::optional<glm::ivec2> pixelAt(glm::vec2 position) const;
    bool sameImage(const WorkspaceLayout& other) const;
};

enum class EditorDisplayContent { Scene, TemporalDiagnostic, FroxelSlice, None, GraphPreview };

// 只保存实际成功呈现的映射与未抖动相机，不持有上一帧纹理或场景引用。
struct PresentedViewport {
    WorkspaceLayout layout;
    std::uint64_t scene = 0;
    RenderViewId view;
    CameraView camera;
    EditorDisplayContent content = EditorDisplayContent::None;
    bool remapped = false;
    std::uint64_t meshRevision = 0;

    bool matches(const WorkspaceLayout& next, std::uint64_t sceneId, RenderViewId viewId,
        std::uint64_t cameraId, std::uint64_t currentMeshRevision) const;
};

}
