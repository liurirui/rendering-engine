#pragma once
#include <Base/Constants.h>
#include <glm/gtc/constants.hpp>
#include <cmath>
#include <cstdint>

NAMESPACE_START

// 同一粒子内依次取样。每个出生编号独立初始化，增删其他发射器不会改变轨迹。
struct ParticleRandom {
    std::uint32_t state;
    float unit() {
        std::uint32_t x = state += 0x9e3779b9u;
        x = (x ^ (x >> 16)) * 0x7feb352du;
        x = (x ^ (x >> 15)) * 0x846ca68bu;
        return float((x ^ (x >> 16)) >> 8) / 16777216.f;
    }
    glm::vec3 direction(float minCosine) {
        const float c = glm::mix(minCosine, 1.f, unit());
        const float r = std::sqrt((std::max)(0.f, 1.f - c*c));
        const float phi = glm::two_pi<float>() * unit();
        return {r * std::cos(phi), r * std::sin(phi), c};
    }
};

NAMESPACE_END
