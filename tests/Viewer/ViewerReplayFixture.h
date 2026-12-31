#pragma once

#include <string_view>
#include <glm/vec3.hpp>

// 窗口回放与独立存档复核使用同一目标和期望颜色。
namespace viewer_project_replay {
inline constexpr std::string_view sphereName = "Dielectric | Roughness 91%";
inline const glm::vec3 savedColor{.875f, .375f, .1875f};
}
