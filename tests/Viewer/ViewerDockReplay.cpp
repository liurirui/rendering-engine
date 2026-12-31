#include <Editor/WorkbenchText.h>
#include "ViewerProjectReplay.h"

#include <Application/Workspace.h>
#include <Engine/Base/Logger.h>
#include <Engine/Renderer/Renderer.h>
#include <GLFW/glfw3.h>
#include <imgui_impl_glfw.h>
#include <imgui_internal.h>
#include <array>
#include <stdexcept>

namespace realtimerenderingengine {
namespace {
using Panel = WorkspacePanel;
using Region = DockRegion;

void expect(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void activateButton(const char* window, const char* key) {
    const auto* target = ImGui::FindWindowByName(window);
    expect(target && target->Active, "Cannot open the dock menu.");
    ImGui::ActivateItemByID(ImHashStr(uiText(key), 0, target->ID));
}

void choose(const char* key) {
    const auto& popups = GImGui->OpenPopupStack;
    expect(!popups.empty() && popups.back().Window, "Expected an open tab menu.");
    ImGui::ActivateItemByID(popups.back().Window->GetID(uiText(key)));
}

struct Drag {
    int x, y, endX, endY;
};

// 1280×720 首屏左 212、右 280、下 136。依次扩展 40、32、30 后，分隔线在 x=252、968 和 y=528。
constexpr std::array drags{
    Drag{209, 247, 249, 247},
    Drag{1002, 285, 970, 285},
    Drag{625, 560, 625, 530},
    Drag{22, 92, 12, 548},   // 层级从左侧移到底栏第一项
    Drag{22, 548, 986, 92},  // 再从底栏移到右侧
    Drag{986, 92, 35, 302},  // 移回已清空的左栏
    Drag{20, 548, 525, 548}  // 资产拖到底栏末尾
};
}

void ViewerProjectReplay::replayDock(unsigned step, const Workspace& workspace, const RenderedFrame& rendered) {
    const auto& bottom = workspace.group(Region::Bottom);
    const auto& left = workspace.group(Region::Left);
    constexpr unsigned framesPerDrag = 7;
    if (step < drags.size() * framesPerDrag) {
        const auto index = step / framesPerDrag;
        const auto& drag = drags[index];
        switch (step % framesPerDrag) {
        case 0:
            if (index == 3) capture_ = "split";
            if (index == 5) capture_ = "docked";
            ImGui_ImplGlfw_CursorPosCallback(window_, drag.x, drag.y);
            break;
        case 1: ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0); break;
        case 2:
            if (index == 1) {
                // 右栏只有一次移动，和释放同批到达。
                ImGui_ImplGlfw_CursorPosCallback(window_, drag.endX, drag.endY);
                ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
            } else {
                ImGui_ImplGlfw_CursorPosCallback(window_, drag.x + 18, drag.y + (index == 0 ? 0 : 16));
            }
            break;
        case 3:
            if (index != 1) ImGui_ImplGlfw_CursorPosCallback(window_, drag.endX, drag.endY);
            if (index == 0) ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
            break;
        case 4: break; // 标签落点先有一帧悬停，下一帧释放。
        case 5:
            if (index >= 2) ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
            break;
        case 6:
            if (index < 2) {
                Logger::Info("Viewer quick splitter release width=" + std::to_string(rendered.displayExtent.x));
                expect(rendered.displayExtent.x == (index == 0 ? 748 : 716), "Splitter dropped the final pointer position.");
            }
            if (index == 2)
                expect(rendered.displayExtent == glm::ivec2(716, 452), "The splitter did not resize the actual display.");
            if (index == 3)
                expect(left.collapsed && bottom.tabs.front() == Panel::Hierarchy, "Left to bottom drag failed.");
            if (index == 4)
                expect(workspace.group(Region::Right).active == Panel::Hierarchy, "Bottom to right drag failed.");
            if (index == 5)
                expect(!left.collapsed && left.active == Panel::Hierarchy, "Drop into the empty left dock failed.");
            if (index == 6)
                expect(bottom.tabs.back() == Panel::Assets && bottom.active == Panel::Assets, "Tab reordering failed.");
            break;
        }
        return;
    }

    switch (step - drags.size() * framesPerDrag) {
    case 0:
        expect(rendered.displayExtent == glm::ivec2(716, 452), "Docking lost user ratios.");
        capture_ = "reordered";
        activateButton("Bottom tabs", "...");
        break;
    case 1: choose("Hide"); break;
    case 2: expect(workspace.hidden(Panel::Assets), "Hide did not affect the active tab."); break;
    case 3:
        capture_ = "hidden";
        activateButton("Workspace header", "Layout");
        break;
    case 4: choose("Assets"); break;
    case 5: expect(!workspace.hidden(Panel::Assets) && bottom.active == Panel::Assets, "Could not reopen hidden tab."); break;
    case 6: activateButton("Left tabs", "..."); break;
    case 7: choose("Collapse group"); break;
    case 9:
        expect(left.collapsed && rendered.displayExtent.x == 968, "Collapsed dock still reserved space.");
        activateButton("Workspace header", "Layout");
        break;
    case 10: choose("Left"); break;
    case 12:
        expect(!left.collapsed && rendered.displayExtent == glm::ivec2(716, 452), "Restored dock lost its size.");
        capture_ = "recovered";
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_M, 0, GLFW_PRESS, 0);
        break;
    case 13:
        expect(workspace.maximized && rendered.displayExtent == glm::ivec2(1280, 618), "M left a resized dock visible.");
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_M, 0, GLFW_RELEASE, 0);
        break;
    case 14: ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_M, 0, GLFW_PRESS, 0); break;
    case 15:
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_M, 0, GLFW_RELEASE, 0);
        expect(!workspace.maximized && bottom.tabs.back() == Panel::Assets && bottom.active == Panel::Assets &&
            rendered.displayExtent == glm::ivec2(716, 452), "M lost tab order or resized ratios.");
        ImGui_ImplGlfw_CursorPosCallback(window_, 249, 247);
        break;
    case 16: case 18:
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
        break;
    case 17: case 19:
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
        break;
    case 20:
        expect(left.ratio == 0. && rendered.displayExtent.x == 756, "Double click did not restore automatic sizing.");
        ImGui_ImplGlfw_CursorPosCallback(window_, 209, 247);
        break;
    case 21:
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
        break;
    case 22:
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
        break;
    case 23:
        expect(left.ratio == 0., "A single click changed the automatic size.");
        // 改用分隔条上另一处按下，避免与上次单击合并。
        ImGui_ImplGlfw_CursorPosCallback(window_, 209, 310);
        break;
    case 24: ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0); break;
    case 25:
        ImGui_ImplGlfw_CursorPosCallback(window_, 249, 247);
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
        break;
    case 27:
        expect(rendered.displayExtent.x == 716, "Quick drag after reset did not restore the intended size.");
        dockComplete_ = true;
        Logger::Info("Viewer dock replay resized three edges, moved and restored tabs at 716x452.");
        break;
    }
}

}
