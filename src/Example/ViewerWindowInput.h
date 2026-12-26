#pragma once

#include "ViewerSession.h"
#include <GLFW/glfw3.h>
#include <Application/WorkbenchInput.h>

namespace realtimerenderingengine {

class EditorUI;

// 先于 ImGui 平台后端安装 GLFW 回调，供平台层保留回调链。
class ViewerWindowInput {
public:
    explicit ViewerWindowInput(GLFWwindow* window);
    ~ViewerWindowInput();
    ViewerWindowInput(const ViewerWindowInput&) = delete;
    ViewerWindowInput& operator=(const ViewerWindowInput&) = delete;

    void bind(ViewerSession& session);
    void suspend();
    const PresentedViewport* previous(const WorkspaceLayout& layout, ViewerSession& session, RenderViewId view) const;
    void presented(const PresentedViewport& viewport) { presented_ = viewport; }
    WorkbenchActions route(const PresentedViewport* previous, bool dragging);
    WorkspaceLayout interact(ViewerSession& session, EditorUI& editor, Workspace& workspace,
        const ViewerWindowStatus& status, RenderViewId view, const WorkbenchActions& actions, bool frozenGraph = false);
    // 无界面时传空，仅从 GLFW 读取相机与演示快捷键。
    ViewerFrameInput sample(bool temporal, const WorkbenchActions* actions);
    // 在 ImGui::NewFrame 消费导航取消之前，记录当前弹窗和输入控件的按键归属。
    void beforeUiFrame();
    bool closeWithoutUi();
    void applyCameraActions(ViewerSession& session, EditorUI& editor, Workspace& workspace,
        const WorkspaceLayout& layout, RenderFrameOptions& options, bool reset);

private:
    static void onFocus(GLFWwindow* window, int focused);
    static void onButton(GLFWwindow* window, int button, int action, int mods);
    static void onScroll(GLFWwindow* window, double horizontal, double vertical);

    GLFWwindow* window_;
    FlyCameraController* camera_ = nullptr;
    PresentedViewport presented_;
    std::optional<Camera> initialCamera_;
    bool escapeWasDown_ = false;
    bool uiOwnedEscape_ = false;
    bool lookReleasePending_ = false;
    bool lostFocus_ = false;
};

}
