#pragma once

#include <Base/Constants.h>
#include <glm/vec3.hpp>
#include <optional>

NAMESPACE_START

enum class FogMediumShape { Box, Sphere };

struct FogDensityProfile {
    float feather = 0.f; // 从外边界向内衰减的局部宽度，范围 [0, 1]。零保持硬边。
    glm::vec3 velocity{0.f}; // 局部单位每秒，按场景时钟平移噪声。零保持静止。
    float ambient = 0.f; // 基础入射项的线性强度，范围 [0, 1]，不缩放灯光贡献。
};

struct FogMedium {
    // 盒的局部半边长为 1，球的局部半径为 1。节点变换将两者放入世界空间。
    FogMediumShape shape = FogMediumShape::Box;
    float extinction = 0.f; // 世界距离的消光系数，单位为 m⁻¹。
    glm::vec3 scatteringAlbedo{1.f}; // 线性 RGB，范围 [0, 1]。
    float noiseStrength = 0.f; // 密度调制比例，范围 [0, 1]。零为均匀介质。
    float noiseFrequency = 1.f; // 每局部坐标单位的噪声格数。指定 profile 时有效范围为 [0, 1024]。
    // 新建介质指定此项以按段覆盖率积分。空值保留早期场景的中点采样和正弦调制。
    std::optional<FogDensityProfile> profile;
};

NAMESPACE_END
