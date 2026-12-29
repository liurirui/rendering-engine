#pragma once

#include <Application/WorkbenchInput.h>
#include <imgui.h>

namespace realtimerenderingengine {

// 必须在 NewFrame 后采集，快捷键只看本次按下，长按不会在退出文本框或观察时重新触发。
inline WorkbenchInput readWorkbenchInput() {
    const auto& io = ImGui::GetIO();
    WorkbenchInput input;
    input.pointer = {io.MousePos.x, io.MousePos.y};
    input.wheel = io.MouseWheel;
    input.focused = !io.AppFocusLost;
    input.popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    input.text = io.WantTextInput;
    input.panelActive = ImGui::IsAnyItemActive();
    input.panelMouse = io.WantCaptureMouse;
    input.panelKeyboard = io.WantCaptureKeyboard;
    input.ctrl = io.KeyCtrl;
    input.shift = io.KeyShift;
    input.alt = io.KeyAlt;
    input.leftPressed = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    input.leftDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    input.rightDown = ImGui::IsMouseDown(ImGuiMouseButton_Right);
    const auto axis = [](ImGuiKey plus, ImGuiKey minus) {
        return float(ImGui::IsKeyDown(plus)) - float(ImGui::IsKeyDown(minus));
    };
    input.flight = {axis(ImGuiKey_D, ImGuiKey_A), axis(ImGuiKey_Q, ImGuiKey_E), axis(ImGuiKey_W, ImGuiKey_S)};
    const auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key, false); };
    if (pressed(ImGuiKey_Escape)) input.key = WorkbenchKey::Escape;
    else if (io.KeyMods == ImGuiMod_Ctrl && pressed(ImGuiKey_Z)) input.key = WorkbenchKey::Undo;
    else if ((io.KeyMods == ImGuiMod_Ctrl && pressed(ImGuiKey_Y)) ||
        (io.KeyMods == (ImGuiMod_Ctrl | ImGuiMod_Shift) && pressed(ImGuiKey_Z))) input.key = WorkbenchKey::Redo;
    else if (!io.KeyMods) {
        if (pressed(ImGuiKey_M)) input.key = WorkbenchKey::Maximize;
        else if (pressed(ImGuiKey_Delete)) input.key = WorkbenchKey::DeleteObject;
        else if (pressed(ImGuiKey_F)) input.key = WorkbenchKey::Focus;
        else if (pressed(ImGuiKey_Q)) input.key = WorkbenchKey::Select;
        else if (pressed(ImGuiKey_W)) input.key = WorkbenchKey::Translate;
        else if (pressed(ImGuiKey_E)) input.key = WorkbenchKey::Rotate;
        else if (pressed(ImGuiKey_R)) input.key = WorkbenchKey::Scale;
    }
    return input;
}

}
