#include "LocalShadow.h"

#include <Renderer/Lighting/LocalLights.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

NAMESPACE_START

namespace {

ShadowAtlasTile perspectiveShadowView(std::uint32_t index, const glm::dvec3& position,
    const glm::dvec3& direction, const glm::dvec3& up, double fieldOfView, double range) {
    const double nearDistance = (std::min)(.05, range * .01);
    const auto projection = glm::perspectiveRH_NO(fieldOfView, 1.0, nearDistance, range);
    const auto clip = glm::mat4(projection * glm::lookAt(position, position + direction, up));
    const auto depthScale = static_cast<float>(range * nearDistance / (range - nearDistance));
    return {index, clip, depthScale};
}

ShadowAtlasTile spotShadowView(std::uint32_t index, const LocalLightData& light) {
    const glm::dvec3 direction(light.directionOuterCos);
    const auto up = std::abs(direction.y) < .99 ? glm::dvec3(0, 1, 0) : glm::dvec3(0, 0, 1);
    return perspectiveShadowView(index, glm::dvec3(light.positionRange), direction, up,
        glm::radians(double(light.outerHalfAngleDegrees) * 2.0), light.positionRange.w);
}

struct PointFace {
    glm::dvec3 direction;
    glm::dvec3 up;
};

// 与默认光照着色器的主轴取面顺序一致。
const std::array<PointFace, 6> pointFaces{{
    {{1, 0, 0}, {0, -1, 0}}, {{-1, 0, 0}, {0, -1, 0}},
    {{0, 1, 0}, {0, 0, 1}}, {{0, -1, 0}, {0, 0, -1}},
    {{0, 0, 1}, {0, -1, 0}}, {{0, 0, -1}, {0, -1, 0}},
}};

} // 匿名命名空间结束

LocalShadowPlan planLocalShadows(LocalLights& lights, const LocalShadowOptions& options, std::uint32_t maxTextureDimension,
    bool includeClusteredLights) {
    for (auto& light : lights.data) light.firstShadowTile = -1;
    LocalShadowPlan plan;
    const auto budget = (std::min)(options.tileBudget, maxLocalShadowTiles);
    if (budget) {
        plan.tilesPerRow = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(budget))));
        const auto largestDimension = (std::min)(maxTextureDimension, static_cast<std::uint32_t>((std::numeric_limits<int>::max)()));
        plan.tileResolution = static_cast<int>((std::min)(options.tileResolution, largestDimension / plan.tilesPerRow));
    }
    const bool atlasPossible = plan.tileResolution >= 8;
    const auto addSpot = [&](LocalLightData& spot) {
        if (!spot.castShadows) return;
        ++plan.stats.requestedTiles;
        if (plan.tiles.size() == budget) {
            ++plan.stats.budgetRejectedTiles;
            return;
        }
        if (!atlasPossible) return;
        spot.firstShadowTile = static_cast<int>(plan.tiles.size());
        plan.tiles.push_back(spotShadowView(static_cast<std::uint32_t>(spot.firstShadowTile), spot));
    };
    const auto addPoint = [&](LocalLightData& point) {
        if (!point.castShadows) return;
        const auto faceCount = static_cast<std::uint32_t>(pointFaces.size());
        plan.stats.requestedTiles += faceCount;
        if (budget - plan.tiles.size() < faceCount) {
            plan.stats.budgetRejectedTiles += faceCount;
            return;
        }
        if (!atlasPossible) return;
        point.firstShadowTile = static_cast<int>(plan.tiles.size());
        // PCF 需要一个边缘纹素，再留半个纹素给取整和投影误差。
        const double fieldOfView = 2.0 * std::atan(double(plan.tileResolution) / (plan.tileResolution - 3));
        for (const auto& face : pointFaces) {
            plan.tiles.push_back(perspectiveShadowView(static_cast<std::uint32_t>(plan.tiles.size()),
                glm::dvec3(point.positionRange), face.direction, face.up, fieldOfView, point.positionRange.w));
        }
    };
    // 先按旧顺序分给固定数组的灯，降级帧与自定义材质可继续使用相同阴影瓦片。
    const auto firstSpot = lights.data.begin() + lights.pointCount;
    const auto fixedSpotEnd = firstSpot + lights.fixedSpotCount();
    const auto fixedPointEnd = lights.data.begin() + lights.fixedPointCount();
    std::for_each(firstSpot, fixedSpotEnd, addSpot);
    std::for_each(lights.data.begin(), fixedPointEnd, addPoint);
    if (includeClusteredLights) {
        std::for_each(fixedSpotEnd, lights.data.end(), addSpot);
        std::for_each(fixedPointEnd, firstSpot, addPoint);
    }
    if (!plan.tiles.empty()) plan.stats.atlasExtent = glm::ivec2(plan.tilesPerRow * plan.tileResolution);
    return plan;
}

NAMESPACE_END
