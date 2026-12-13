#include "WorkbenchStyle.h"
#include <imgui.h>

namespace realtimerenderingengine {
namespace {
constexpr ImVec4 rgb(unsigned code) {
    return {float(code >> 16) / 255.f, float((code >> 8) & 255) / 255.f, float(code & 255) / 255.f, 1.f};
}
}

void applyWorkbenchStyle() {
    auto& style = ImGui::GetStyle();
    style = ImGuiStyle{};
    style.WindowMinSize = {1, 1};
    style.WindowPadding = {8, 8};
    style.FramePadding = {8, 7};
    style.ItemSpacing = {8, 4};
    style.ItemInnerSpacing = {4, 4};
    style.IndentSpacing = 16;
    style.ScrollbarSize = 12;
    style.GrabMinSize = 12;
    style.FrameRounding = style.GrabRounding = style.ScrollbarRounding = style.PopupRounding = 4;
    style.DisabledAlpha = .55f;
    auto& colors = style.Colors;
    colors[ImGuiCol_WindowBg] = colors[ImGuiCol_PopupBg] = rgb(0x191d24);
    colors[ImGuiCol_ChildBg] = colors[ImGuiCol_ScrollbarBg] = rgb(0x111419);
    colors[ImGuiCol_Border] = colors[ImGuiCol_Separator] = rgb(0x343c48);
    colors[ImGuiCol_Text] = rgb(0xe9edf3);
    colors[ImGuiCol_TextDisabled] = rgb(0xa7b1c1);
    colors[ImGuiCol_FrameBg] = colors[ImGuiCol_Button] = rgb(0x222832);
    colors[ImGuiCol_Header] = colors[ImGuiCol_ButtonActive] = rgb(0x224667);
    colors[ImGuiCol_HeaderHovered] = colors[ImGuiCol_FrameBgHovered] = colors[ImGuiCol_ButtonHovered] = rgb(0x30445a);
    colors[ImGuiCol_HeaderActive] = colors[ImGuiCol_FrameBgActive] = rgb(0x305880);
    colors[ImGuiCol_SliderGrab] = rgb(0x4988be);
    colors[ImGuiCol_SliderGrabActive] = colors[ImGuiCol_CheckMark] = colors[ImGuiCol_NavHighlight] = rgb(0x62b5ff);
}

}
