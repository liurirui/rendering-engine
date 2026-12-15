#pragma once

#include <Assets/AssetTypes.h>
#include <Base/Camera.h>
#include <algorithm>
#include <cmath>

NAMESPACE_START

// 仅对已验证的静态层级使用。按未抖动的显示网格计算，动态分辨率不会改变选级阈值。
inline std::size_t projectedMeshLevel(const MeshPrimitive& part, const glm::mat4& world,
    const CameraView& camera, int displayHeight, float budgetPixels, std::optional<std::size_t> previous) {
    if (part.levels.size() < 2 || part.levels[1].geometricError <= 0.f ||
        displayHeight <= 0 || !std::isfinite(budgetPixels) || budgetPixels <= 0.f) return 0;

    const auto& bounds = part.levels.front().bounds;
    if (!bounds.isValid()) return 0;
    const auto localToView = camera.view * world;
    const auto eye = bounds.transformed(localToView);
    const float depth = -eye.max.z;
    if (!(depth > Camera::nearPlane)) return 0;

    // 最大奇异值平方以 AᵀA 的最大绝对行和为界，非均匀缩放及父节点产生的剪切也适用。
    const glm::mat3 basis(localToView);
    const glm::mat3 gram = glm::transpose(basis) * basis;
    float scale2 = 0.f;
    for (int i = 0; i < 3; ++i)
        scale2 = (std::max)(scale2, glm::dot(glm::abs(gram[i]), glm::vec3(1.f)));
    const float focal = .5f * displayHeight * std::abs(camera.projection[1][1]);
    const float pixelsPerUnit = focal * std::sqrt(scale2) / depth;
    if (!std::isfinite(pixelsPerUnit) || pixelsPerUnit <= 0.f) return 0;

    std::size_t selected = 0;
    for (std::size_t i = 1; i < part.levels.size(); ++i) {
        const auto& level = part.levels[i];
        // 远离需低于下限、接近需超过上限。首次呈现没有可沿用的历史。
        const float threshold = !previous ? 1.f : (*previous >= i ? 1.1f : .9f);
        if (!level.bounds.isValid() || level.geometricError * pixelsPerUnit > budgetPixels * threshold) break;
        selected = i;
    }
    return selected;
}

NAMESPACE_END
