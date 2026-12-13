#pragma once

#include "ViewerPresentation.h"
#include <array>
#include <vector>
#include <Base/Camera.h>
#include <Renderer/RenderFrameOptions.h>

namespace realtimerenderingengine {

enum class WorkspacePanel { Hierarchy, Inspector, Environment, Rendering, Assets, Imports, Console, Profiler, Graph };
enum class DockRegion { Left, Right, Bottom };

// 显示名称可以翻译。配置和 ImGui 窗口始终按固定标识关联面板。
const char* panelKey(WorkspacePanel panel);

struct PanelGroup {
    std::vector<WorkspacePanel> tabs;
    WorkspacePanel active;
};

class Workspace {
public:
    const PanelGroup& group(DockRegion region) const { return groups_[static_cast<unsigned>(region)]; }
    void activate(WorkspacePanel panel);
    bool temporaryOpen = false;

private:
    using Panel = WorkspacePanel;
    std::array<PanelGroup, 3> groups_{{
        {{Panel::Hierarchy}, Panel::Hierarchy},
        {{Panel::Inspector, Panel::Environment, Panel::Rendering}, Panel::Inspector},
        {{Panel::Assets, Panel::Imports, Panel::Console, Panel::Profiler, Panel::Graph}, Panel::Assets}
    }};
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

enum class EditorDisplayContent { Scene, TemporalDiagnostic, FroxelSlice, None };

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
