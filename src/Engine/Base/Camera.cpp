#include "Camera.h"
#include <atomic>
#include <cmath>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

NAMESPACE_START

Camera::Identity::Identity() noexcept {
    static std::atomic<std::uint64_t> next{1};
    value = next.fetch_add(1, std::memory_order_relaxed);
}

static std::optional<glm::vec3> unprojectPoint(const glm::mat4& inverseViewProjection, const glm::vec3& ndc) {
    const glm::vec4 world = inverseViewProjection * glm::vec4(ndc, 1.f);
    if (std::abs(world.w) < 1e-6f || !std::isfinite(world.w)) return std::nullopt;
    const glm::vec3 point = glm::vec3(world) / world.w;
    if (glm::any(glm::isnan(point)) || glm::any(glm::isinf(point))) return std::nullopt;
    return point;
}

std::optional<glm::vec3> CameraView::worldPointFromNdc(const glm::vec3& ndc) const {
    return unprojectPoint(glm::inverse(viewProjection()), ndc);
}

bool CameraView::screenRay(const glm::vec2& point, const glm::vec2& viewportSize,
    glm::vec3& origin, glm::vec3& direction) const {
    if (viewportSize.x <= 0.0f || viewportSize.y <= 0.0f) return false;

    const glm::vec2 ndc = point / viewportSize * glm::vec2(2.0f, -2.0f) + glm::vec2(-1.0f, 1.0f);
    const glm::mat4 inverse = glm::inverse(viewProjection());
    const auto nearPoint = unprojectPoint(inverse, glm::vec3(ndc, -1.f));
    const auto farPoint = unprojectPoint(inverse, glm::vec3(ndc, 1.f));
    if (!nearPoint || !farPoint) return false;

    origin = *nearPoint;
    direction = glm::normalize(*farPoint - origin);
    return true;
}

CameraView Camera::getView(float aspectRatio, float clipNear) const {
    CameraView result;
    result.view = GetViewMatrix();
    result.projection = glm::perspective(glm::radians(verticalFov_), aspectRatio, clipNear, farPlane);
    result.position = position_;
    result.cameraId = identity_.value;
    return result;
}

Camera::Camera(glm::vec3 position, glm::vec3 up, float yaw, float pitch)
    : position_(position), worldUp_(up) {
    setOrientation(yaw, pitch);
}

glm::mat4 Camera::GetViewMatrix() const {
    return glm::lookAt(position_, position_ + forward_, up_);
}

void Camera::setOrientation(float yaw, float pitch) {
    yaw_ = yaw;
    pitch_ = pitch;
    const auto yawRadians = glm::radians(yaw);
    const auto pitchRadians = glm::radians(pitch);
    forward_ = glm::normalize(glm::vec3(glm::cos(yawRadians) * glm::cos(pitchRadians),
        glm::sin(pitchRadians), glm::sin(yawRadians) * glm::cos(pitchRadians)));
    right_ = glm::normalize(glm::cross(forward_, worldUp_));
    up_ = glm::normalize(glm::cross(right_, forward_));
}

NAMESPACE_END
