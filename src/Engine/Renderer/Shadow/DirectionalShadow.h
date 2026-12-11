#pragma once

#include <Base/Constants.h>
#include <glm/glm.hpp>
#include <optional>

NAMESPACE_START

struct CameraView;
struct DirectionalShadowSettings;
class RenderQueue;

// 使用未抖动的透视相机和世界空间投影体，返回引擎 [-1, 1] 深度约定的光空间矩阵。
std::optional<glm::mat4> directionalShadowMatrix(const CameraView& view, const glm::vec3& direction,
    const DirectionalShadowSettings& settings, const RenderQueue& queue);

NAMESPACE_END
