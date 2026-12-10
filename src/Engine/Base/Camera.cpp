#include "Camera.h"
#include <atomic>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

NAMESPACE_START

Camera::Identity::Identity() noexcept {
    static std::atomic<std::uint64_t> next{1};
    value = next.fetch_add(1, std::memory_order_relaxed);
}

bool CameraView::screenRay(const glm::vec2& point, const glm::vec2& viewportSize,
    glm::vec3& origin, glm::vec3& direction) const {
    if (viewportSize.x <= 0.0f || viewportSize.y <= 0.0f) return false;

    const glm::vec2 ndc = point / viewportSize * glm::vec2(2.0f, -2.0f) + glm::vec2(-1.0f, 1.0f);
    const glm::mat4 inverse = glm::inverse(viewProjection());
    const glm::vec4 nearPoint = inverse * glm::vec4(ndc, -1.0f, 1.0f);
    const glm::vec4 farPoint = inverse * glm::vec4(ndc, 1.0f, 1.0f);
    if (glm::abs(nearPoint.w) < 1e-6f || glm::abs(farPoint.w) < 1e-6f) return false;

    origin = glm::vec3(nearPoint) / nearPoint.w;
    direction = glm::normalize(glm::vec3(farPoint) / farPoint.w - origin);
    return true;
}

CameraView Camera::getView(float aspectRatio) const {
    CameraView result;
    result.view = GetViewMatrix();
    result.projection = glm::perspective(glm::radians(verticalFov_), aspectRatio, 0.1f, 1000.0f);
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
