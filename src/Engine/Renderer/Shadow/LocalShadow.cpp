#include "LocalShadow.h"

#include <Base/Light.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

NAMESPACE_START

namespace {

bool validLocalLight(const PointLight* light) {
    if (!light || !std::isfinite(light->getIntensity()) || light->getIntensity() <= 0.f ||
        !std::isfinite(light->getRange()) || light->getRange() <= 0.f) return false;
    const auto& position = light->getPosition();
    return !glm::any(glm::isnan(position)) && !glm::any(glm::isinf(position));
}

ShadowAtlasTile perspectiveShadowView(std::uint32_t index, const glm::dvec3& position,
    const glm::dvec3& direction, const glm::dvec3& up, double fieldOfView, double range) {
    const double nearDistance = (std::min)(.05, range * .01);
    const auto projection = glm::perspectiveRH_NO(fieldOfView, 1.0, nearDistance, range);
    const auto clip = glm::mat4(projection * glm::lookAt(position, position + direction, up));
    const auto depthScale = static_cast<float>(range * nearDistance / (range - nearDistance));
    return {index, clip, depthScale};
}

ShadowAtlasTile spotShadowView(std::uint32_t index, const SpotLight& light) {
    const glm::dvec3 direction(light.getDirection());
    const auto up = std::abs(direction.y) < .99 ? glm::dvec3(0, 1, 0) : glm::dvec3(0, 0, 1);
    return perspectiveShadowView(index, light.getPosition(), direction, up,
        glm::radians(double(light.outerHalfAngle()) * 2.0), light.getRange());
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

LocalShadowPlan planLocalShadows(const std::vector<const SpotLight*>& spots,
    const std::vector<const PointLight*>& points, const LocalShadowOptions& options, std::uint32_t maxTextureDimension) {
    LocalShadowPlan plan;
    const auto budget = (std::min)(options.tileBudget, maxLocalShadowTiles);
    if (budget) {
        plan.tilesPerRow = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(budget))));
        const auto largestDimension = (std::min)(maxTextureDimension, static_cast<std::uint32_t>((std::numeric_limits<int>::max)()));
        plan.tileResolution = static_cast<int>((std::min)(options.tileResolution, largestDimension / plan.tilesPerRow));
    }
    const bool atlasPossible = plan.tileResolution >= 8;
    for (const auto* light : spots) {
        if (plan.spots.size() == maxForwardSpotLights) break;
        if (!validLocalLight(light)) continue;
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
    for (const auto* light : points) {
        if (plan.points.size() == maxForwardPointLights) break;
        if (!light) continue;
        auto& point = plan.points.emplace_back(ForwardPointLight{light});
        if (!light->castShadows || !validLocalLight(light)) continue;
        const auto faceCount = static_cast<std::uint32_t>(pointFaces.size());
        plan.stats.requestedTiles += faceCount;
        if (budget - plan.tiles.size() < faceCount) {
            plan.stats.budgetRejectedTiles += faceCount;
            continue;
        }
        if (!atlasPossible) continue;
        point.firstShadowTile = static_cast<int>(plan.tiles.size());
        // PCF 需要一个边缘纹素，再留半个纹素给取整和投影误差。
        const double fieldOfView = 2.0 * std::atan(double(plan.tileResolution) / (plan.tileResolution - 3));
        for (const auto& face : pointFaces) {
            plan.tiles.push_back(perspectiveShadowView(static_cast<std::uint32_t>(plan.tiles.size()),
                light->getPosition(), face.direction, face.up, fieldOfView, light->getRange()));
        }
    }
    if (!plan.tiles.empty()) plan.stats.atlasExtent = glm::ivec2(plan.tilesPerRow * plan.tileResolution);
    return plan;
}

NAMESPACE_END
