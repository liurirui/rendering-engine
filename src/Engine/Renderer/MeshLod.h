#pragma once

#include <Assets/AssetTypes.h>
#include <Base/Camera.h>
#include <Scene/MeshPose.h>
#include <algorithm>
#include <cmath>
#include <limits>

NAMESPACE_START

// 按未抖动的显示网格计算，动态分辨率不会改变选级阈值。蒙皮各级必须保留原有权重分区。
inline std::size_t projectedMeshLevel(const MeshPrimitive& part, const glm::mat4& world,
    const CameraView& camera, int displayHeight, float budgetPixels, std::optional<std::size_t> previous,
    const MeshPose* pose = nullptr) {
    if (part.levels.size() < 2 || part.levels[1].geometricError <= 0.f ||
        displayHeight <= 0 || !std::isfinite(budgetPixels) || budgetPixels <= 0.f) return 0;

    const auto& bounds = part.levels.front().bounds;
    if (!bounds.isValid()) return 0;
    const auto localToView = camera.view * world;
    float depth = std::numeric_limits<float>::max();
    float scale2 = 0.f;
    const auto include = [&](const glm::mat4& transform) {
        depth = (std::min)(depth, -bounds.transformed(transform).max.z);
        // 最大奇异值平方以 AᵀA 的最大绝对行和为界，适用于非均匀缩放及剪切。
        const glm::mat3 basis(transform);
        const glm::mat3 gram = glm::transpose(basis) * basis;
        for (int i = 0; i < 3; ++i)
            scale2 = (std::max)(scale2, glm::dot(glm::abs(gram[i]), glm::vec3(1.f)));
    };
    // 保留零权重顶点的原始位置。动画中手臂伸向镜头或骨骼放大时，按最保守的投影选级。
    include(localToView);
    if (pose) {
        for (const auto& joint : pose->joints) include(localToView * joint);
    }
    if (!(depth > Camera::nearPlane)) return 0;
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
