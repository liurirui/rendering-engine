#pragma once

#include "ViewerSession.h"
#include <glfw3.h>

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
    ViewerFrameInput sample(bool temporal);
    bool closeShortcut();

private:
    static void onButton(GLFWwindow* window, int button, int action, int mods);
    static void onScroll(GLFWwindow* window, double horizontal, double vertical);

    GLFWwindow* window_;
    FlyCameraController* camera_ = nullptr;
    bool escapeWasDown_ = false;
};

}
