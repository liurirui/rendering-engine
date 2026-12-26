#include "DirectionalShadow.h"

#include <Renderer/RenderQueue.h>
#include <Base/Camera.h>
#include <Base/Light.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

NAMESPACE_START

namespace {

bool finite(const glm::dvec3& point) {
    return !glm::any(glm::isnan(point)) && !glm::any(glm::isinf(point));
}

using FrustumCorners = std::array<glm::dvec3, 8>;

std::optional<FrustumCorners> viewSpaceCorners(const glm::dmat4& projection, double nearDistance, double farDistance) {
    const auto inverse = glm::inverse(projection);
    FrustumCorners corners;
    std::size_t index = 0;
    for (const double distance : {nearDistance, farDistance}) {
        const auto clipDepth = projection * glm::dvec4(0, 0, -distance, 1);
        for (const double y : {-1.0, 1.0}) {
            for (const double x : {-1.0, 1.0}) {
                const auto point = inverse * glm::dvec4(x, y, clipDepth.z / clipDepth.w, 1);
                const auto cartesian = glm::dvec3(point) / point.w;
                if (!finite(cartesian)) return std::nullopt;
                corners[index++] = cartesian;
            }
        }
    }
    return corners;
}

struct ShadowAxis {
    double minimum;
    double maximum;
};

ShadowAxis snappedAxis(double center, double radius, int pixels, int filterRadius) {
    const int padding = 2 * (1 + filterRadius);
    if (pixels <= padding) return {center - radius, center + radius};
    // 两边均留出 PCF 半径与一个纹素的取整余量。
    const auto extent = radius * pixels / (pixels - padding);
    const auto texel = 2.0 * extent / pixels;
    const auto snappedCenter = std::round(center / texel) * texel;
    return {snappedCenter - extent, snappedCenter + extent};
}

std::optional<glm::dvec3> normalizedDirection(const glm::vec3& direction, const DirectionalShadowSettings& settings) {
    const auto directionLength = glm::length(glm::dvec3(direction));
    if (settings.width <= 0 || settings.height <= 0 || !std::isfinite(directionLength) || directionLength < 1e-6)
        return std::nullopt;
    return glm::dvec3(direction) / directionLength;
}

glm::dvec3 shadowUp(const glm::dvec3& direction) {
    return std::abs(direction.y) < .99 ? glm::dvec3(0, 1, 0) : glm::dvec3(0, 0, 1);
}

std::optional<float> shadowDistance(const DirectionalShadowSettings& settings) {
    if (!std::isfinite(settings.maxDistance) || settings.maxDistance <= Camera::nearPlane) return std::nullopt;
    return (std::min)(settings.maxDistance, Camera::farPlane);
}

struct ShadowSlice {
    ShadowAxis x, y;
    double back, front;

    glm::mat4 matrix(const glm::dmat4& lightView, double extraDepth) const {
        const double nearZ = front + extraDepth;
        const double padding = (std::max)(.01, (nearZ - back) * .001);
        const auto projection = glm::orthoRH_NO(x.minimum, x.maximum, y.minimum, y.maximum,
            -nearZ - padding, -back + padding);
        return glm::mat4(projection * lightView);
    }
};

std::optional<ShadowSlice> fitReceivers(const CameraView& view, const glm::dmat4& cameraToLight,
    double nearDistance, double farDistance, const DirectionalShadowSettings& settings) {
    const auto corners = viewSpaceCorners(glm::dmat4(view.projection), nearDistance, farDistance);
    if (!corners) return std::nullopt;

    glm::dvec3 center(0.0);
    for (const auto& corner : *corners) center += corner;
    center /= corners->size();
    // 在相机空间求包围球半径。相机平移和旋转不会改变投影宽高。
    double radius = 0.0;
    for (const auto& corner : *corners) radius = (std::max)(radius, glm::length(corner - center));
    if (!std::isfinite(radius) || radius <= 1e-6) return std::nullopt;

    const auto lightCenter = glm::dvec3(cameraToLight * glm::dvec4(center, 1));
    if (!finite(lightCenter)) return std::nullopt;
    const int filterRadius = directionalShadowFiltering(settings).radius;
    const auto x = snappedAxis(lightCenter.x, radius, settings.width, filterRadius);
    const auto y = snappedAxis(lightCenter.y, radius, settings.height, filterRadius);
    double back = (std::numeric_limits<double>::max)();
    double front = (std::numeric_limits<double>::lowest)();
    for (const auto& corner : *corners) {
        const double z = (cameraToLight * glm::dvec4(corner, 1)).z;
        if (!std::isfinite(z)) return std::nullopt;
        back = (std::min)(back, z);
        front = (std::max)(front, z);
    }

    return ShadowSlice{x, y, back, front};
}

// 同一盏灯的各级只有覆盖范围不同。每个世界包围盒只投影一次，分别扩展相交分区的近端。
bool extendToCasters(const RenderQueue& queue, const glm::dmat4& lightView, ShadowSlice* slices, std::size_t count) {
    // 光线沿灯空间的 -Z 前进。相交的投影体只需扩展受光区域朝向灯的一端。
    bool hasUnknownCaster = false;
    const auto depth = glm::abs(glm::dvec3(lightView[0].z, lightView[1].z, lightView[2].z));
    const auto right = glm::abs(glm::dvec3(lightView[0].x, lightView[1].x, lightView[2].x));
    const auto up = glm::abs(glm::dvec3(lightView[0].y, lightView[1].y, lightView[2].y));
    for (const auto index : queue.shadowOrder) {
        const auto& bounds = queue.items[index].worldBounds;
        if (!bounds.isValid() || !finite(bounds.min) || !finite(bounds.max)) {
            hasUnknownCaster = true;
            continue;
        }
        const glm::dvec3 minimum(bounds.min), maximum(bounds.max);
        const auto midpoint = glm::dvec3(lightView * glm::dvec4((minimum + maximum) * 0.5, 1));
        const auto half = (maximum - minimum) * 0.5;
        const double halfX = glm::dot(right, half), halfY = glm::dot(up, half);
        const double casterFront = midpoint.z + glm::dot(depth, half);
        for (std::size_t i = 0; i < count; ++i) {
            auto& slice = slices[i];
            if (midpoint.x + halfX < slice.x.minimum || midpoint.x - halfX > slice.x.maximum ||
                midpoint.y + halfY < slice.y.minimum || midpoint.y - halfY > slice.y.maximum) continue;
            slice.front = (std::max)(slice.front, casterFront);
        }
    }
    return hasUnknownCaster;
}

std::optional<DirectionalShadowCascades> fitCascades(const CameraView& view, const glm::dmat4& cameraToLight,
    const DirectionalShadowSettings& settings, float distance, ShadowSlice* slices) {
    if (settings.cascadeCount != 3 && settings.cascadeCount != 4) return std::nullopt;
    const float lambda = std::isfinite(settings.splitLambda) ? std::clamp(settings.splitLambda, 0.f, 1.f) : .5f;
    const float blend = std::isfinite(settings.cascadeBlendFraction) ?
        std::clamp(settings.cascadeBlendFraction, 0.f, .5f) : .1f;
    DirectionalShadowCascades result;
    result.count = settings.cascadeCount;
    float start = Camera::nearPlane;
    float fitStart = start;
    for (std::size_t index = 0; index < result.count; ++index) {
        const bool last = index + 1 == result.count;
        const float fraction = static_cast<float>(index + 1) / static_cast<float>(result.count);
        const float linear = glm::mix(Camera::nearPlane, distance, fraction);
        const float logarithmic = Camera::nearPlane * std::pow(distance / Camera::nearPlane, fraction);
        // 混合两种分割以保留近处细节，同时限制远段的间隔。
        const float end = last ? distance : glm::mix(linear, logarithmic, lambda);
        if (end <= start) return std::nullopt;
        const auto fitted = fitReceivers(view, cameraToLight, fitStart, end, settings);
        if (!fitted) return std::nullopt;
        const float blendStart = last ? end : end - (end - start) * blend;
        slices[index] = *fitted;
        result.views[index].endDistance = end;
        result.views[index].blendStartDistance = blendStart;
        start = end;
        fitStart = blendStart;
    }
    return result;
}

} // 匿名命名空间结束

DirectionalShadowFiltering directionalShadowFiltering(const DirectionalShadowSettings& settings) {
    DirectionalShadowFiltering result;
    switch (settings.filter) {
    case DirectionalShadowFilter::Hard: result.radius = 0; break;
    case DirectionalShadowFilter::PCF3x3: result.radius = 1; break;
    case DirectionalShadowFilter::PCF5x5: result.radius = 2; break;
    }
    if (std::isfinite(settings.constantBiasTexels)) result.constantBiasTexels = std::clamp(settings.constantBiasTexels, 0.f, 8.f);
    if (std::isfinite(settings.slopeBiasTexels)) result.slopeBiasTexels = std::clamp(settings.slopeBiasTexels, 0.f, 8.f);
    return result;
}

float directionalShadowDepthPerTexel(const glm::mat4& clipFromWorld, int width, int height) {
    if (width <= 0 || height <= 0) return 0.f;
    const auto rows = glm::transpose(clipFromWorld);
    const float samplesPerWorldX = static_cast<float>(width) * glm::length(glm::vec3(rows[0]));
    const float samplesPerWorldY = static_cast<float>(height) * glm::length(glm::vec3(rows[1]));
    const float coarserAxis = (std::min)(samplesPerWorldX, samplesPerWorldY);
    if (coarserAxis <= 0.f || !std::isfinite(coarserAxis)) return 0.f;
    // 正交投影中，同一世界步长对应的 NDC 深度增量与位置无关。
    return glm::length(glm::vec3(rows[2])) / coarserAxis;
}

DirectionalShadowPlan planDirectionalShadows(const CameraView& view, const glm::vec3& direction,
    const DirectionalShadowSettings& settings, const RenderQueue& queue) {
    DirectionalShadowPlan plan;
    const auto lightDirection = normalizedDirection(direction, settings);
    if (!lightDirection) return {};
    const auto lightUp = shadowUp(*lightDirection);
    if (!settings.fitCamera) {
        if (!std::isfinite(settings.extent) || settings.extent <= 0.f ||
            !std::isfinite(settings.nearPlane) || !std::isfinite(settings.farPlane) || settings.nearPlane >= settings.farPlane)
            return {};
        const auto projection = glm::orthoRH_NO(-settings.extent, settings.extent, -settings.extent, settings.extent,
            settings.nearPlane, settings.farPlane);
        plan.single = projection * glm::lookAt(glm::vec3(-40.0 * *lightDirection), glm::vec3(0), glm::vec3(lightUp));
        return plan;
    }
    const auto distance = shadowDistance(settings);
    if (!distance) return {};
    const auto lightView = glm::lookAt(glm::dvec3(0), *lightDirection, lightUp);
    const auto cameraToLight = lightView * glm::inverse(glm::dmat4(view.view));
    const auto single = fitReceivers(view, cameraToLight, Camera::nearPlane, *distance, settings);
    if (!single) return {};

    std::array<ShadowSlice, 1 + maxDirectionalShadowCascades> slices{};
    slices[0] = *single;
    plan.cascades = fitCascades(view, cameraToLight, settings, *distance, slices.data() + 1);
    const auto count = plan.cascades ? plan.cascades->count : 0;
    // 没有包围数据的投影体仍提交，各区按自身最远距离保留纵深余量。
    const bool unknown = extendToCasters(queue, lightView, slices.data(), 1 + count);
    plan.single = slices[0].matrix(lightView, unknown ? *distance : 0.);
    for (std::size_t i = 0; i < count; ++i) {
        auto& cascade = plan.cascades->views[i];
        cascade.clipFromWorld = slices[i + 1].matrix(lightView, unknown ? cascade.endDistance : 0.);
    }
    return plan;
}

NAMESPACE_END
