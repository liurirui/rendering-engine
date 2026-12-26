#include "GlfwImGuiContext.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>

namespace realtimerenderingengine {

GlfwImGuiContext::~GlfwImGuiContext() {
    shutdown();
}

bool GlfwImGuiContext::initialize(GLFWwindow* window, PlatformInit initializePlatform) {
    if (context_) return true;
    IMGUI_CHECKVERSION();
    context_ = ImGui::CreateContext();
    makeCurrent();
    auto& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();
    if (initializePlatform(window, true)) return true;

    ImGui::DestroyContext(context_);
    context_ = nullptr;
    return false;
}

void GlfwImGuiContext::makeCurrent() const {
    ImGui::SetCurrentContext(context_);
}

void GlfwImGuiContext::beginFrame() {
    auto& flags = ImGui::GetIO().ConfigFlags;
    if ((flags & ImGuiConfigFlags_NavEnableGamepad) && !gamepadReady_) {
        // 首次查询会初始化手柄服务。没有设备时仍允许热插拔，只有平台报错才撤销请求，避免逐帧重试。
        glfwGetError(nullptr); // 此前的错误已由宿主回调记录，只判断本次查询。
        glfwJoystickPresent(GLFW_JOYSTICK_1);
        gamepadReady_ = glfwGetError(nullptr) == GLFW_NO_ERROR;
        if (!gamepadReady_) flags &= ~ImGuiConfigFlags_NavEnableGamepad;
    }
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
}

ImDrawData* GlfwImGuiContext::finishFrame() const {
    ImGui::Render();
    return ImGui::GetDrawData();
}

void GlfwImGuiContext::shutdown() {
    if (!context_) return;
    const auto previous = ImGui::GetCurrentContext();
    makeCurrent();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext(context_);
    if (previous != context_) ImGui::SetCurrentContext(previous);
    context_ = nullptr;
    gamepadReady_ = false;
}

}
