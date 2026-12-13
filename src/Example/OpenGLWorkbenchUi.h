#pragma once

#include "GlfwImGuiContext.h"

namespace realtimerenderingengine {

// 在 GLFW 的 OpenGL 上下文有效期间拥有 ImGui 的显卡资源。
class OpenGLWorkbenchUi {
public:
    ~OpenGLWorkbenchUi();
    bool initialize(GLFWwindow* window, const char* glslVersion);
    void beginFrame(bool replaceFonts = false);
    void render();
    void shutdown();

private:
    GlfwImGuiContext window_;
    bool initialized_ = false;
};

}
