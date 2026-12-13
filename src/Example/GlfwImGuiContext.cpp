#include "GlfwImGuiContext.h"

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
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    ImGui::StyleColorsDark();
    if (initializePlatform(window, true)) return true;

    ImGui::DestroyContext(context_);
    context_ = nullptr;
    return false;
}

void GlfwImGuiContext::makeCurrent() const {
    ImGui::SetCurrentContext(context_);
}

void GlfwImGuiContext::beginFrame() const {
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
}

}
