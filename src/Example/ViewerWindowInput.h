#pragma once

#include "ViewerSession.h"
#include <glfw3.h>
#include <Application/Workspace.h>

namespace realtimerenderingengine {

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
    ViewerFrameInput sample(bool temporal, const PresentedViewport* previous);
    bool closeShortcut();

private:
    static void onButton(GLFWwindow* window, int button, int action, int mods);
    static void onScroll(GLFWwindow* window, double horizontal, double vertical);

    GLFWwindow* window_;
    FlyCameraController* camera_ = nullptr;
    PresentedViewport presented_;
    bool escapeWasDown_ = false;
};

}
