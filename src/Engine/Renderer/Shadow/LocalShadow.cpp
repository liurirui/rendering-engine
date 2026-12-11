#include "LocalShadow.h"

#include <Base/Light.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

NAMESPACE_START

namespace {

bool validSpot(const SpotLight* light) {
    if (!light || !std::isfinite(light->getIntensity()) || light->getIntensity() <= 0.f ||
        !std::isfinite(light->getRange()) || light->getRange() <= 0.f) return false;
    const auto& position = light->getPosition();
    return !glm::any(glm::isnan(position)) && !glm::any(glm::isinf(position));
}

ShadowAtlasTile spotShadowView(std::uint32_t index, const SpotLight& light) {
    const glm::dvec3 position(light.getPosition()), direction(light.getDirection());
    const auto up = std::abs(direction.y) < .99 ? glm::dvec3(0, 1, 0) : glm::dvec3(0, 0, 1);
    const double range = light.getRange();
    const double nearDistance = (std::min)(.05, range * .01);
    // 锥形光束的外半角决定覆盖范围。投影仍沿用引擎 [-1,1] 裁剪深度。
    const auto projection = glm::perspectiveRH_NO(glm::radians(double(light.outerHalfAngle()) * 2.0), 1.0,
        nearDistance, range);
    const auto clip = glm::mat4(projection * glm::lookAt(position, position + direction, up));
    const auto depthScale = static_cast<float>(range * nearDistance / (range - nearDistance));
    return {index, clip, depthScale};
}

} // 匿名命名空间结束

LocalShadowPlan planSpotShadows(const std::vector<const SpotLight*>& lights, const LocalShadowOptions& options,
    std::uint32_t maxTextureDimension) {
    LocalShadowPlan plan;
    const auto budget = (std::min)(options.tileBudget, maxLocalShadowTiles);
    if (budget) {
        plan.tilesPerRow = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(budget))));
        const auto largestDimension = (std::min)(maxTextureDimension, static_cast<std::uint32_t>((std::numeric_limits<int>::max)()));
        plan.tileResolution = static_cast<int>((std::min)(options.tileResolution, largestDimension / plan.tilesPerRow));
    }
    const bool atlasPossible = plan.tileResolution >= 8;
    for (const auto* light : lights) {
        if (plan.spots.size() == maxForwardSpotLights) break;
        if (!validSpot(light)) continue;
        auto& spot = plan.spots.emplace_back(ForwardSpotLight{light});
        if (!light->castShadows) continue;
        ++plan.stats.requestedTiles;
        if (plan.tiles.size() == budget) {
            ++plan.stats.budgetRejectedTiles;
            continue;
        }
        if (!atlasPossible) continue;
        spot.shadowTile = static_cast<int>(plan.tiles.size());
        plan.tiles.push_back(spotShadowView(static_cast<std::uint32_t>(spot.shadowTile), *light));
    }
    if (!plan.tiles.empty()) plan.stats.atlasExtent = glm::ivec2(plan.tilesPerRow * plan.tileResolution);
    return plan;
}

NAMESPACE_END
