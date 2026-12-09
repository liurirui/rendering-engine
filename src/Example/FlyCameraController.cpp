#include "FlyCameraController.h"

namespace realtimerenderingengine {

void FlyCameraController::move(const glm::vec3& intent, float deltaSeconds) {
    const float distance = speed_ * glm::clamp(deltaSeconds, 0.0f, 0.05f);
    const glm::vec3 movement = camera_.right() * intent.x +
        camera_.worldUp() * intent.y + camera_.forward() * intent.z;
    camera_.setPosition(camera_.position() + movement * distance);
}

void FlyCameraController::look(float horizontalDelta, float verticalDelta) {
    const auto yaw = camera_.yaw() + horizontalDelta * sensitivity_;
    const auto pitch = glm::clamp(camera_.pitch() + verticalDelta * sensitivity_, -89.0f, 89.0f);
    camera_.setOrientation(yaw, pitch);
}

void FlyCameraController::scroll(float verticalDelta) {
    camera_.setVerticalFov(glm::clamp(camera_.verticalFov() - verticalDelta, 1.0f, 45.0f));
}

} // namespace realtimerenderingengine
