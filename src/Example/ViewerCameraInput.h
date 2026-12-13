#pragma once

#include "FlyCameraController.h"
#include <Application/Workspace.h>
#include <imgui.h>

namespace realtimerenderingengine {

// 在 ImGui 合并本帧事件之后判定手势归属。调用者负责 GLFW 光标模式和虚拟光标位置。
inline glm::vec3 routeCameraInput(FlyCameraController& camera, const PresentedViewport* previous,
    bool focused, bool rightDown, glm::vec3 motion) {
    const auto* io = ImGui::GetCurrentContext() ? &ImGui::GetIO() : nullptr;
    const bool popup = io && ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    const bool blocked = io && (io->WantCaptureMouse || !previous ||
        !previous->layout.visible.contains({io->MousePos.x, io->MousePos.y}));
    // 操作过面板后，仅导航焦点也会令 WantCaptureKeyboard 为真。旋转和移动共用一次
    // 右键捕获，实际输入框、控件拖动与弹窗才阻止相机接管，避免两种运动各自判定。
    const bool editing = io && (io->WantTextInput || ImGui::IsAnyItemActive() ||
        ImGui::IsMouseDown(ImGuiMouseButton_Left));
    const bool available = focused && !popup && !editing && (!io || previous);
    const bool looking = camera.updateLookCapture(rightDown, available, blocked);
    if (io && available && (looking || !blocked) && io->MouseWheel != 0.f) camera.scroll(io->MouseWheel);
    return looking ? motion : glm::vec3(0.f);
}

}
