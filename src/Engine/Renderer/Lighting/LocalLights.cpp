#include "LocalLights.h"

#include <Renderer/RenderFrameInput.h>
#include <RHI/Shader.h>
#include <algorithm>
#include <cmath>
#include <string>

NAMESPACE_START

namespace {

bool finiteVector(const glm::vec3& value) {
    return !glm::any(glm::isnan(value)) && !glm::any(glm::isinf(value));
}

LocalLightData packLight(const PointLight& light) {
    const auto position = light.getPosition();
    const auto range = light.getRange();
    const auto color = light.getColor();
    const auto intensity = light.getIntensity();
    const bool inverseSquare = light.attenuationModel() == LocalLightAttenuationModel::InverseSquare;
    // 旧衰减和平方反比共用同一分母与距离淡出公式。{0,0,1} 将分母化为距离平方。
    const auto coefficients = inverseSquare ? glm::vec3(0, 0, 1) :
        glm::vec3(light.getConstantAttenuation(), light.getLinearAttenuation(), light.getQuadraticAttenuation());
    LocalLightData result;
    // 无效记录仍占用旧点光数组的位置。零强度使其在后续计算中无贡献。
    if (!finiteVector(position) || !(range > 0.f) || (inverseSquare && !std::isfinite(range)) || !finiteVector(color) ||
        !std::isfinite(intensity) || !finiteVector(coefficients)) return result;
    result.positionRange = glm::vec4(position, range);
    result.colorIntensity = glm::vec4(color, intensity);
    result.attenuationInnerCos = glm::vec4(coefficients, 0.f);
    // 旧点光允许无穷作用距离，阴影仍要求有限投影范围。
    result.castShadows = light.castShadows && intensity > 0.f && std::isfinite(range);
    return result;
}

} // 匿名命名空间结束

std::size_t LocalLights::fixedPointCount() const {
    return (std::min)(pointCount, maxFixedPoints);
}

std::size_t LocalLights::fixedSpotCount() const {
    return (std::min)(data.size() - pointCount, maxFixedSpots);
}

LocalLights collectLocalLights(const RenderFrameInput& input) {
    LocalLights lights;
    lights.data.reserve(input.pointLights.size() + input.spotLights.size());
    for (const auto* point : input.pointLights) {
        if (point) lights.data.push_back(packLight(*point));
    }
    lights.pointCount = lights.data.size();
    for (const auto* spot : input.spotLights) {
        if (!spot || !std::isfinite(spot->getRange())) continue;
        auto entry = packLight(*spot);
        if (entry.colorIntensity.w <= 0.f) continue;
        entry.kind = LocalLightKind::Spot;
        entry.outerHalfAngleDegrees = spot->outerHalfAngle();
        entry.directionOuterCos = glm::vec4(spot->getDirection(), std::cos(glm::radians(spot->outerHalfAngle())));
        entry.attenuationInnerCos.w = std::cos(glm::radians(spot->innerHalfAngle()));
        lights.data.push_back(entry);
    }
    return lights;
}

void bindFixedLocalLights(Shader& shader, const LocalLights& lights, bool hasShadowAtlas) {
    const auto pointCount = lights.fixedPointCount();
    const auto spotCount = lights.fixedSpotCount();
    shader.setInt("pointLightCount", static_cast<int>(pointCount));
    shader.setInt("spotLightCount", static_cast<int>(spotCount));
    const auto bind = [&](const LocalLightData& entry, std::size_t index) {
        const bool isSpot = entry.kind == LocalLightKind::Spot;
        const auto prefix = (isSpot ? "spot[" : "point[") + std::to_string(index) + "].";
        shader.setVec3((prefix + "position").c_str(), glm::vec3(entry.positionRange));
        shader.setVec3((prefix + "color").c_str(), glm::vec3(entry.colorIntensity));
        shader.setFloat((prefix + "intensity").c_str(), entry.colorIntensity.w);
        shader.setFloat((prefix + "range").c_str(), entry.positionRange.w);
        const int shadowTile = hasShadowAtlas ? entry.firstShadowTile : -1;
        if (isSpot) {
            shader.setVec3((prefix + "direction").c_str(), glm::vec3(entry.directionOuterCos));
            shader.setVec3((prefix + "attenuation").c_str(), glm::vec3(entry.attenuationInnerCos));
            shader.setFloat((prefix + "innerCos").c_str(), entry.attenuationInnerCos.w);
            shader.setFloat((prefix + "outerCos").c_str(), entry.directionOuterCos.w);
            shader.setInt((prefix + "shadowTile").c_str(), shadowTile);
        } else {
            shader.setFloat((prefix + "constant").c_str(), entry.attenuationInnerCos.x);
            shader.setFloat((prefix + "linear").c_str(), entry.attenuationInnerCos.y);
            shader.setFloat((prefix + "quadratic").c_str(), entry.attenuationInnerCos.z);
            shader.setInt((prefix + "firstShadowTile").c_str(), shadowTile);
        }
    };
    for (std::size_t index = 0; index < pointCount; ++index) bind(lights.data[index], index);
    for (std::size_t index = 0; index < spotCount; ++index) bind(lights.data[lights.pointCount + index], index);
}

NAMESPACE_END
