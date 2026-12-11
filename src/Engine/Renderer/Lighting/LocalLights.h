#pragma once

#include <Base/Constants.h>
#include <glm/glm.hpp>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

NAMESPACE_START

struct RenderFrameInput;
class Shader;

enum class LocalLightKind : std::int32_t { Point, Spot };

// 一条连续的灯光记录。四个 vec4 和最后四个标量满足 std430 数组布局。
struct alignas(16) LocalLightData {
    glm::vec4 positionRange{0.f};       // 世界空间位置和作用半径。
    glm::vec4 colorIntensity{0.f};      // 线性 RGB 和进入衰减公式的光强。
    glm::vec4 directionOuterCos{0.f};   // 聚光方向和外半角余弦。
    glm::vec4 attenuationInnerCos{0.f}; // 距离衰减的常数、一次和二次项，以及聚光内半角余弦。
    LocalLightKind kind = LocalLightKind::Point;
    std::int32_t castShadows = 0;
    std::int32_t firstShadowTile = -1;  // 点光的六面连续，聚光只用第一个瓦片。
    float outerHalfAngleDegrees = 0.f;  // 分配聚光阴影视图时保留原始锥角精度。
};

static_assert(std::is_standard_layout_v<LocalLightData> && std::is_trivially_copyable_v<LocalLightData>);
static_assert(alignof(LocalLightData) == 16 && sizeof(LocalLightData) == 80);
static_assert(offsetof(LocalLightData, colorIntensity) == 16 && offsetof(LocalLightData, directionOuterCos) == 32 &&
    offsetof(LocalLightData, attenuationInnerCos) == 48 && offsetof(LocalLightData, kind) == 64 &&
    offsetof(LocalLightData, firstShadowTile) == 72);

struct LocalLights {
    static constexpr std::size_t maxFixedPoints = 8;
    static constexpr std::size_t maxFixedSpots = 8;

    // 点光记录在前，聚光紧随其后，各自保持宿主的提交次序。
    std::vector<LocalLightData> data;
    std::size_t pointCount = 0;
    std::size_t fixedPointCount() const;
    std::size_t fixedSpotCount() const;
};

LocalLights collectLocalLights(const RenderFrameInput& input);
void bindFixedLocalLights(Shader& shader, const LocalLights& lights, bool hasShadowAtlas);

NAMESPACE_END
