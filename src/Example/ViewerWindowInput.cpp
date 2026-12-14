#include "ViewerWindowInput.h"
#include "ViewerCameraInput.h"

#include <imgui.h>

namespace realtimerenderingengine {
namespace {
const ImGuiIO* editorInput() {
    return ImGui::GetCurrentContext() ? &ImGui::GetIO() : nullptr;
}
}

ViewerWindowInput::ViewerWindowInput(GLFWwindow* window) : window_(window) {
    glfwSetWindowUserPointer(window_, this);
    glfwSetWindowFocusCallback(window_, onFocus);
    glfwSetMouseButtonCallback(window_, onButton);
    glfwSetScrollCallback(window_, onScroll);
}

ViewerWindowInput::~ViewerWindowInput() {
    glfwSetWindowFocusCallback(window_, nullptr);
    glfwSetMouseButtonCallback(window_, nullptr);
    glfwSetScrollCallback(window_, nullptr);
    glfwSetWindowUserPointer(window_, nullptr);
}

void ViewerWindowInput::bind(ViewerSession& session) {
    suspend();
    camera_ = &session.flyCamera();
    initialCamera_ = session.camera();
    // 场景切换时若右键仍按着，必须等待松开后再捕获新场景输入。
    suspend();
    glfwSetInputMode(window_, GLFW_STICKY_KEYS, session.isTemporalDemo() ? GLFW_TRUE : GLFW_FALSE);
}

void ViewerWindowInput::suspend() {
    presented_ = {};
    if (!camera_) return;
    const bool wasLooking = camera_->isLooking();
    camera_->updateLookCapture(glfwGetMouseButton(window_, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS, false, false);
    if (wasLooking) glfwSetInputMode(window_, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
}

const PresentedViewport* ViewerWindowInput::previous(const WorkspaceLayout& layout, ViewerSession& session,
    RenderViewId view) const {
    return presented_.matches(layout, session.scene().getInstanceId(), view,
        session.camera().getView(1.f).cameraId, session.scene().meshEditRevision())
        ? &presented_ : nullptr;
}

void ViewerWindowInput::onFocus(GLFWwindow* window, int focused) {
    auto* input = static_cast<ViewerWindowInput*>(glfwGetWindowUserPointer(window));
    // 失焦与恢复可能发生在同一次事件轮询内。保留边沿，不能只查末尾的焦点电平。
    if (input && !focused) input->lostFocus_ = true;
}

WorkbenchActions ViewerWindowInput::route(const PresentedViewport* previous, bool dragging) {
    auto input = readWorkbenchInput();
    input.focused &= !lostFocus_ && glfwGetWindowAttrib(window_, GLFW_FOCUSED) == GLFW_TRUE;
    lostFocus_ = false;
    input.escapeOwned = uiOwnedEscape_;
    // GLFW 在轮询中先结算位移，ImGui 可能稍后才合并松键。直到释放帧结束都由相机占用，
    // 同时禁止用尚未更新的右键电平重新捕获。
    auto actions = routeWorkbench(input, previous, camera_->isLooking() || lookReleasePending_, dragging);
    if (lookReleasePending_) {
        actions.allowLook = false;
        if (!input.rightDown) lookReleasePending_ = false;
    }
    return actions;
}

ViewerFrameInput ViewerWindowInput::sample(bool temporal, const PresentedViewport* previous,
    const WorkbenchActions* actions) {
    ViewerFrameInput input;
    const auto* io = editorInput();
    const bool focused = glfwGetWindowAttrib(window_, GLFW_FOCUSED) == GLFW_TRUE;
    const auto down = [this](int key) { return glfwGetKey(window_, key) == GLFW_PRESS; };
    if (temporal) {
        input.temporalKeys = {down(GLFW_KEY_F6), down(GLFW_KEY_F7), down(GLFW_KEY_HOME), down(GLFW_KEY_F8)};
        input.acceptTemporalKeys = actions ? actions->temporalKeys : focused && (!io || !io->WantCaptureKeyboard);
    }
    const bool wasLooking = camera_->isLooking();
    if (actions) {
        input.cameraMotion = applyCameraInput(*camera_, *actions, actions->input.flight);
    } else {
        const bool rightDown = glfwGetMouseButton(window_, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS;
        const auto axis = [&](int positive, int negative) {
            return static_cast<float>(down(positive)) - static_cast<float>(down(negative));
        };
        const glm::vec3 motion{axis(GLFW_KEY_D, GLFW_KEY_A), axis(GLFW_KEY_Q, GLFW_KEY_E), axis(GLFW_KEY_W, GLFW_KEY_S)};
        input.cameraMotion = routeCameraInput(*camera_, previous, focused, rightDown, motion);
    }
    const bool looking = camera_->isLooking();
    if (looking != wasLooking)
        glfwSetInputMode(window_, GLFW_CURSOR, looking ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
    if (!looking) return input;

    // GLFW 在捕获后初始化虚拟光标，先记录它作为后续事件的起点。
    double x, y;
    glfwGetCursorPos(window_, &x, &y);
    camera_->sampleCursorPosition(x, y);
    return input;
}

void ViewerWindowInput::beforeUiFrame() {
    uiOwnedEscape_ = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup) ||
        ImGui::IsAnyItemActive() || ImGui::GetIO().WantTextInput;
}

bool ViewerWindowInput::closeShortcut(Workspace& workspace) {
    const auto* io = editorInput();
    if (!io) {
        const bool down = glfwGetKey(window_, GLFW_KEY_ESCAPE) == GLFW_PRESS;
        const bool pressed = down && !escapeWasDown_;
        escapeWasDown_ = down;
        if (!pressed) return false;
        if (!camera_ || !camera_->isLooking()) return true;
        suspend();
        return false;
    }
    // 使用平台后端本帧的按下边沿。不能再在 NewFrame 之前按 GLFW 电平提前关窗。
    if (uiOwnedEscape_ || !ImGui::IsKeyPressed(ImGuiKey_Escape, false)) return false;
    if (camera_ && camera_->isLooking()) {
        suspend();
        return false;
    }
    if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup) || io->WantTextInput ||
        ImGui::IsAnyItemActive() || ImGui::IsMouseDown(ImGuiMouseButton_Left)) return false;
    if (workspace.dismissLayer()) return false;
    return !io->WantCaptureKeyboard;
}

void ViewerWindowInput::resetCamera(ViewerSession& session, RenderFrameOptions& options) {
    if (!initialCamera_) return;
    suspend();
    session.camera() = *initialCamera_;
    options.resetMotionHistory = true;
}

void ViewerWindowInput::onButton(GLFWwindow* window, int button, int action, int) {
    if (button != GLFW_MOUSE_BUTTON_RIGHT || action != GLFW_RELEASE) return;
    auto* input = static_cast<ViewerWindowInput*>(glfwGetWindowUserPointer(window));
    if (!input || !input->camera_) return;
    auto& camera = *input->camera_;
    const bool wasLooking = camera.isLooking();
    if (wasLooking && editorInput()) input->lookReleasePending_ = true;
    if (wasLooking && glfwGetWindowAttrib(window, GLFW_FOCUSED) == GLFW_TRUE &&
        glfwGetWindowAttrib(window, GLFW_ICONIFIED) == GLFW_FALSE) {
        double x, y;
        glfwGetCursorPos(window, &x, &y);
        camera.releaseLookCapture(x, y);
    } else {
        camera.updateLookCapture(false, false, false);
    }
    if (wasLooking) glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
}

void ViewerWindowInput::onScroll(GLFWwindow* window, double, double vertical) {
    auto* input = static_cast<ViewerWindowInput*>(glfwGetWindowUserPointer(window));
    if (!input || !input->camera_) return;
    if (!editorInput()) input->camera_->scroll(static_cast<float>(vertical));
}

}
