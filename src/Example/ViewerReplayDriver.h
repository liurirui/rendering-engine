#pragma once

#include <Application/ProjectInteraction.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

struct GLFWwindow;

namespace realtimerenderingengine {
class EditorUI;
class ViewerSession;
class Workspace;
struct RenderedFrame;
struct RenderFrameOptions;
struct ViewerWindowStatus;
struct ViewerWindowReplay;
struct WorkbenchActions;

// 窗口和帧数据由宿主持有，回放只在对应的回调期间借用。
struct ReplayEditorFrame {
    ViewerSession& session;
    const RenderedFrame& frame;
    const ViewerWindowStatus& window;
    const EditorUI& editor;
    const Workspace& workspace;
    RenderFrameOptions& options;
    const WorkbenchActions& input;
    std::optional<ProjectAction>& action;
};

struct ReplayPresentation {
    ViewerSession& session;
    const ViewerWindowStatus& window;
    const std::vector<std::uint8_t>* pixels;
    double frameStart;
    float sceneTime;
    bool displayed;
};

class ViewerReplayDriver {
public:
    virtual ~ViewerReplayDriver() = default;
    virtual void beforeImports(ViewerSession&) {}
    virtual double frameTime(ViewerSession&) = 0;
    virtual float uiScale() const { return 1.f; }
    virtual void afterEditorDraw(const ReplayEditorFrame&) {}
    virtual bool wantsPixels() const { return false; }
    // 只有回放的全部断言均已完成才返回 true，提前关闭窗口视为失败。
    virtual bool afterPresent(const ReplayPresentation& frame) = 0;
};

#ifdef VIEWER_TEST_REPLAY
inline constexpr bool viewerReplayEnabled = true;
std::unique_ptr<ViewerReplayDriver> createViewerReplay(GLFWwindow*, const ViewerWindowReplay&, bool clock, const char* backend);
#else
inline constexpr bool viewerReplayEnabled = false;
inline std::unique_ptr<ViewerReplayDriver> createViewerReplay(GLFWwindow*, const ViewerWindowReplay&, bool, const char*) {
    return nullptr;
}
#endif

}
