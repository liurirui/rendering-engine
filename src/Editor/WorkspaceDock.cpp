#include "WorkbenchText.h"
#include "WorkspaceDock.h"

#include <imgui.h>
#include <algorithm>
#include <cstring>
#include <cmath>

namespace realtimerenderingengine {
namespace {
const char* tabLabel(WorkspacePanel tab) {
    // 内部 ID 不依赖显示语言。无中文系统字体时保留短标签，窄栏仍能切换常用页。
    constexpr const char* chinese[]{"层级###Hierarchy", "检查器###Inspector", "环境###Environment", "渲染###Rendering",
        "资产###Assets", "导入###Imports", "控制台###Console", "分析器###Profiler", "帧图###Graph"};
    constexpr const char* latin[]{"Hierarchy###Hierarchy", "Inspect###Inspector", "Env###Environment", "Render###Rendering",
        "Assets###Assets", "Imports###Imports", "Console###Console", "Profiler###Profiler", "Graph###Graph"};
    return (chineseUi() ? chinese : latin)[static_cast<unsigned>(tab)];
}

constexpr char payloadType[] = "WorkspacePanel";
const char* regionName(DockRegion region) {
    constexpr const char* names[]{"Left", "Right", "Bottom"};
    return uiText(names[static_cast<unsigned>(region)]);
}

void beginHandle(const char* title, WorkspaceRect area) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, {1, 1});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::SetNextWindowPos({float(area.origin.x), float(area.origin.y)});
    ImGui::SetNextWindowSize({float(area.size.x), float(area.size.y)});
    ImGui::Begin(title, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar(3);
}
}

WorkspaceRect WorkspaceDock::split(DockRegion region, WorkspaceRect rect) {
    constexpr const char* names[]{"Left splitter", "Right splitter", "Bottom splitter"};
    const int axis = region == DockRegion::Bottom ? 1 : 0;
    const bool left = region == DockRegion::Left;
    const int width = layout_.units(5);
    if (rect.size[axis] <= width || rect.size[1 - axis] <= 0) return rect;
    auto handle = rect;
    handle.size[axis] = width;
    rect.size[axis] -= width;
    if (left) handle.origin.x += rect.size.x;
    else rect.origin[axis] += width;

    // 热区完全落在停靠区内，从按下时的边界累计位移，避免拖动开始时跳到鼠标中心。
    beginHandle(names[static_cast<unsigned>(region)], handle);
    ImGui::InvisibleButton("##Split", {float(handle.size.x), float(handle.size.y)});
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered();
    if (active || hovered) ImGui::SetMouseCursor(axis ? ImGuiMouseCursor_ResizeNS : ImGuiMouseCursor_ResizeEW);
    auto* state = ImGui::GetStateStorage();
    const auto initial = ImGui::GetID("Initial size");
    const auto startAt = ImGui::GetID("Start pointer");
    const auto dragging = ImGui::GetID("Dragging");
    const auto& io = ImGui::GetIO();
    const float pointer = axis ? io.MousePos.y : io.MousePos.x;
    if (ImGui::IsItemActivated()) {
        const bool reset = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        if (reset) workspace_.resize(region, 0.);
        state->SetFloat(initial, reset ? 0.f : float(rect.size[axis] + width));
        state->SetFloat(startAt, pointer);
        state->SetBool(dragging, false);
    }
    // 最后一段移动与松开可能同帧到达。此时 ImGui 已清除 ActiveId 和拖动标志。
    const bool released = ImGui::IsItemDeactivated() && ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    const float size = state->GetFloat(initial);
    if ((active || released) && size > 0.f && ImGui::IsMousePosValid()) {
        const float delta = pointer - state->GetFloat(startAt);
        if (state->GetBool(dragging) || std::abs(delta) >= io.MouseDragThreshold) {
            state->SetBool(dragging, true);
            const auto extent = size + (left ? delta : -delta);
            workspace_.resize(region, (std::max)(1.f, extent) / layout_.logical[axis]);
        }
    }
    const auto color = active || hovered ? ImGuiCol_SliderGrabActive : ImGuiCol_Border;
    const auto start = ImGui::GetItemRectMin();
    const auto end = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddRectFilled(start, active || hovered ? end :
        (axis ? ImVec2(end.x, start.y + 1.f) : ImVec2(start.x + 1.f, end.y)), ImGui::GetColorU32(color));
    ImGui::End();
    return rect;
}

void WorkspaceDock::dropTarget(DockRegion region, std::size_t position, bool insert) {
    if (!ImGui::BeginDragDropTarget()) return;
    const auto* payload = ImGui::AcceptDragDropPayload(payloadType,
        ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
    if (payload && payload->DataSize == sizeof(WorkspacePanel)) {
        const auto start = ImGui::GetItemRectMin();
        const auto end = ImGui::GetItemRectMax();
        const auto color = ImGui::GetColorU32(ImGuiCol_SliderGrabActive);
        if (insert) {
            const bool after = ImGui::GetIO().MousePos.x >= (start.x + end.x) * .5f;
            if (after) ++position;
            const auto x = after ? end.x : start.x;
            ImGui::GetForegroundDrawList()->AddLine({x, start.y}, {x, end.y}, color, 2.f);
        } else {
            ImGui::GetForegroundDrawList()->AddRect(start, end, color);
        }
        if (payload->IsDelivery()) {
            WorkspacePanel panel;
            std::memcpy(&panel, payload->Data, sizeof(panel));
            move_ = Move{panel, region, position};
        }
    }
    ImGui::EndDragDropTarget();
}

void WorkspaceDock::tabMenu(WorkspacePanel panel, DockRegion region) {
    if (ImGui::MenuItem(uiText("Hide"))) workspace_.hide(panel);
    if (ImGui::MenuItem(uiText("Collapse group"))) workspace_.collapse(region, true);
    if (ImGui::MenuItem(uiText("Move to start"))) move_ = Move{panel, region, 0};
    if (ImGui::MenuItem(uiText("Move to end"))) move_ = Move{panel, region, SIZE_MAX};
    ImGui::Separator();
    for (auto target : dockRegions) {
        if (ImGui::MenuItem(regionName(target), nullptr, target == region))
            move_ = Move{panel, target, SIZE_MAX};
    }
}

void WorkspaceDock::tabs(DockRegion region) {
    const auto& group = workspace_.group(region);
    const auto active = group.active;
    const auto available = ImGui::GetContentRegionAvail().x;
    const auto gap = ImGui::GetStyle().ItemSpacing.x;
    const auto moreWidth = ImGui::GetFrameHeight() + layout_.units(5);
    const auto padding = ImGui::GetStyle().FramePadding.x;
    const auto tabWidth = [padding](WorkspacePanel tab) {
        return ImGui::CalcTextSize(tabLabel(tab), nullptr, true).x + 2 * padding;
    };
    float total = moreWidth;
    for (auto tab : group.tabs)
        if (!workspace_.hidden(tab)) total += gap + tabWidth(tab);
    const bool overflow = total > available;
    const float end = ImGui::GetCursorPosX() + available - moreWidth;
    for (std::size_t i = 0; i < group.tabs.size(); ++i) {
        const auto tab = group.tabs[i];
        if (workspace_.hidden(tab) || (overflow && tab != active)) continue;
        const auto key = tabLabel(tab);
        const float width = (std::min)(tabWidth(tab), available - moreWidth - gap);
        ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, {.5f, .5f});
        if (ImGui::Selectable(key, tab == active, 0, {width, ImGui::GetFrameHeight()})) workspace_.activate(tab);
        ImGui::PopStyleVar();
        if (tab == active) {
            const auto a = ImGui::GetItemRectMin();
            const auto b = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddRectFilled({a.x, b.y - 2.f}, b, ImGui::GetColorU32(ImGuiCol_CheckMark));
        }
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload(payloadType, &tab, sizeof(tab));
            ImGui::TextUnformatted(uiText(panelKey(tab)));
            ImGui::EndDragDropSource();
        }
        dropTarget(region, i, true);
        if (ImGui::BeginPopupContextItem()) {
            tabMenu(tab, region);
            ImGui::EndPopup();
        }
        ImGui::SameLine();
    }
    // 页签过多时保留活动页，其余页签通过末尾菜单切换，避免把按钮挤出窄栏。
    const auto gapWidth = end - ImGui::GetCursorPosX() - gap;
    if (gapWidth > 1.f) {
        ImGui::InvisibleButton("##Append", {gapWidth, ImGui::GetFrameHeight()});
        dropTarget(region, SIZE_MAX, false);
        ImGui::SameLine();
    }
    ImGui::SetCursorPosX(end);
    if (ImGui::Button("...", {moreWidth, 0})) ImGui::OpenPopup("Tab options");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(uiText("Switch, move or hide tabs"));
    if (ImGui::BeginPopup("Tab options")) {
        for (auto tab : group.tabs)
            if (ImGui::MenuItem(uiText(panelKey(tab)), nullptr, tab == active)) workspace_.activate(tab);
        ImGui::Separator();
        tabMenu(active, region);
        ImGui::EndPopup();
    }
}

void WorkspaceDock::emptyTarget(DockRegion region, WorkspaceRect rect) {
    constexpr const char* names[]{"Drop left", "Drop right", "Drop bottom"};
    beginHandle(names[static_cast<unsigned>(region)], rect);
    ImGui::Button(regionName(region), {float(rect.size.x), float(rect.size.y)});
    dropTarget(region, SIZE_MAX, false);
    ImGui::End();
}

void WorkspaceDock::finish() {
    // 最后一页移走后该区域为零宽，只在拖动期间临时提供落点。
    const auto* payload = ImGui::GetDragDropPayload();
    if (payload && payload->IsDataType(payloadType) && !layout_.compact && !workspace_.maximized) {
        const auto& area = layout_.image;
        const glm::ivec2 size{layout_.units(80), layout_.units(40)};
        const auto y = area.origin.y + (area.size.y - size.y) / 2;
        if (!layout_.left.size.x) emptyTarget(DockRegion::Left, {{area.origin.x, y}, size});
        if (!layout_.right.size.x) emptyTarget(DockRegion::Right, {{area.origin.x + area.size.x - size.x, y}, size});
        if (!layout_.bottom.size.y) {
            const auto x = area.origin.x + (area.size.x - size.x) / 2;
            emptyTarget(DockRegion::Bottom, {{x, area.origin.y + area.size.y - size.y}, size});
        }
    }
    if (move_) workspace_.dock(move_->panel, move_->region, move_->position);
}

}
