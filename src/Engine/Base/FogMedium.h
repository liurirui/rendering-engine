#pragma once

#include <Base/Constants.h>
#include <glm/vec3.hpp>

NAMESPACE_START

enum class FogMediumShape { Box, Sphere };

struct FogMedium {
    // 盒的局部半边长为 1，球的局部半径为 1。节点变换将两者放入世界空间。
    FogMediumShape shape = FogMediumShape::Box;
    float extinction = 0.f; // 世界距离的消光系数，单位为 m⁻¹。
    glm::vec3 scatteringAlbedo{1.f}; // 线性 RGB，范围 [0, 1]。
    float noiseStrength = 0.f; // 密度调制比例，范围 [0, 1]。零为均匀介质。
    float noiseFrequency = 1.f; // 每局部坐标单位的噪声周期数。
};

NAMESPACE_END
