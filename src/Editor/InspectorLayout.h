#pragma once

#include <imgui.h>
#include <glm/glm.hpp>
#include <glm/gtc/color_space.hpp>
#include <string>

namespace realtimerenderingengine {

// 仅对显示色卡截断超出 SDR 范围的分量，线性材质参数保留 HDR 精度。
inline glm::vec3 materialPreviewColor(glm::vec3 linear) {
    return glm::convertLinearToSRGB(glm::clamp(linear, 0.f, 1.f));
}

// 窄面板的复合输入单独占行，避免标签和最后一个分量被滚动条截断。
inline bool narrowInspector() {
    return ImGui::GetContentRegionAvail().x < ImGui::GetFontSize() * 28.f;
}

inline std::string fieldLabel(const char* label) {
    if (!narrowInspector()) return label;
    ImGui::TextUnformatted(label);
    ImGui::SetNextItemWidth(-1.f);
    return std::string("##") + label;
}

// 只有剩余宽度能容纳完整按钮时才把它放在同一行。
inline void sameLineIfFits(const char* label, bool radio = false) {
    const auto& style = ImGui::GetStyle();
    const float width = ImGui::CalcTextSize(label).x + style.FramePadding.x * 2 +
        (radio ? ImGui::GetFrameHeight() + style.ItemInnerSpacing.x : 0.f);
    const float edge = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + width <= edge) ImGui::SameLine();
}

}
