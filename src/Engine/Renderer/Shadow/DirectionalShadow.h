#pragma once

#include <Base/Constants.h>
#include <glm/glm.hpp>
#include <array>
#include <cstddef>
#include <optional>

NAMESPACE_START

struct CameraView;
struct DirectionalShadowSettings;
class RenderQueue;

inline constexpr std::size_t maxDirectionalShadowCascades = 4;

struct DirectionalShadowCascade {
    glm::mat4 clipFromWorld{1.f};
    float endDistance = 0.f;
    float blendStartDistance = 0.f;
};

struct DirectionalShadowCascades {
    std::array<DirectionalShadowCascade, maxDirectionalShadowCascades> views;
    std::size_t count = 0;
};

struct DirectionalShadowFiltering {
    int radius = 1;
    float constantBiasTexels = .25f;
    float slopeBiasTexels = .75f;
};

DirectionalShadowFiltering directionalShadowFiltering(const DirectionalShadowSettings& settings);

// 将较粗一轴的世界纹素换算为 [0,1] 阴影比较深度单位。
float directionalShadowDepthPerTexel(const glm::mat4& clipFromWorld, int width, int height);

// 使用未抖动的透视相机和世界空间投影体，返回引擎 [-1, 1] 深度约定的光空间矩阵。
std::optional<glm::mat4> directionalShadowMatrix(const CameraView& view, const glm::vec3& direction,
    const DirectionalShadowSettings& settings, const RenderQueue& queue);

// 深度均为相机正向视距。下一层的拟合从前一层的混合起点开始，保证两层同时覆盖交界。
std::optional<DirectionalShadowCascades> directionalShadowCascades(const CameraView& view,
    const glm::vec3& direction, const DirectionalShadowSettings& settings, const RenderQueue& queue);

NAMESPACE_END
