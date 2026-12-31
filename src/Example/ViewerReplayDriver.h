#pragma once

#include <Application/ProjectInteraction.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

struct GLFWwindow;

namespace realtimerenderingengine {
class AssetManager;
class RenderContext;
struct ViewerImportOptions;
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
    AssetManager& assets;
    std::size_t visibleItems;
    bool vsync;
};

class ViewerReplayDriver {
public:
    virtual ~ViewerReplayDriver() = default;
    virtual void observeMinimizedWindow() {}
    virtual void beforeImports(ViewerSession&) {}
    virtual double frameTime(ViewerSession&) = 0;
    virtual float uiScale() const { return 1.f; }
    virtual void afterEditorDraw(const ReplayEditorFrame&) {}
    virtual bool wantsPixels() const { return false; }
    // 返回 true 请求正常关窗。需要验证排空的回放在会话关闭后检查票据终态。
    virtual bool afterPresent(const ReplayPresentation& frame) = 0;
    virtual void afterClose(ViewerSession&) {}
};

#ifdef VIEWER_TEST_REPLAY
inline constexpr bool viewerReplayEnabled = true;
void configureReplayImports(const ViewerWindowReplay&, ViewerImportOptions&);
std::unique_ptr<ViewerReplayDriver> createViewerReplay(GLFWwindow*, const ViewerWindowReplay&, RenderContext&, const char* backend);
#else
inline constexpr bool viewerReplayEnabled = false;
inline void configureReplayImports(const ViewerWindowReplay&, ViewerImportOptions&) {}
inline std::unique_ptr<ViewerReplayDriver> createViewerReplay(GLFWwindow*, const ViewerWindowReplay&, RenderContext&, const char*) {
    return nullptr;
}
#endif

}
