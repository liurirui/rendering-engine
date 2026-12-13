#include "OpenGLWorkbenchUi.h"

#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

namespace realtimerenderingengine {

OpenGLWorkbenchUi::~OpenGLWorkbenchUi() {
    shutdown();
}

bool OpenGLWorkbenchUi::initialize(GLFWwindow* window, const char* glslVersion) {
    if (initialized_) return true;
    if (!window_.initialize(window, ImGui_ImplGlfw_InitForOpenGL)) return false;
    initialized_ = ImGui_ImplOpenGL3_Init(glslVersion);
    if (!initialized_) window_.shutdown();
    return initialized_;
}

void OpenGLWorkbenchUi::beginFrame(bool replaceFonts) {
    window_.makeCurrent();
    if (replaceFonts) {
        // 此时新图集已经构建成功。GL 对已提交绘制保留旧纹理引用。
        ImGui_ImplOpenGL3_DestroyFontsTexture();
        ImGui_ImplOpenGL3_CreateFontsTexture();
    }
    ImGui_ImplOpenGL3_NewFrame();
    window_.beginFrame();
}

void OpenGLWorkbenchUi::render() {
    ImGui_ImplOpenGL3_RenderDrawData(window_.finishFrame());
}

void OpenGLWorkbenchUi::shutdown() {
    if (!initialized_) return;
    window_.makeCurrent();
    ImGui_ImplOpenGL3_Shutdown();
    window_.shutdown();
    initialized_ = false;
}

}
