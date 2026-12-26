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

// 单区投影同时用于不支持级联的材质和图集失败时的回退。
struct DirectionalShadowPlan {
    std::optional<glm::mat4> single;
    std::optional<DirectionalShadowCascades> cascades;
};

// 所有分区使用同一未抖动相机和灯空间，输出引擎 [-1, 1] 深度约定的光空间矩阵。
DirectionalShadowPlan planDirectionalShadows(const CameraView& view, const glm::vec3& direction,
    const DirectionalShadowSettings& settings, const RenderQueue& queue);

NAMESPACE_END
