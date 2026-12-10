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

bool FlyCameraController::updateLookCapture(bool buttonDown, bool inputAvailable, bool uiCapturesMouse) {
    const bool pressed = buttonDown && !lookButtonWasDown_;
    lookButtonWasDown_ = buttonDown;
    const bool looking = inputAvailable && buttonDown && (looking_ || (pressed && !uiCapturesMouse));
    if (looking != looking_) previousCursorPosition_.reset();
    looking_ = looking;
    return looking_;
}

void FlyCameraController::sampleCursorPosition(double x, double y) {
    if (!looking_) return;

    const glm::dvec2 current(x, y);
    if (previousCursorPosition_) {
        const auto delta = current - *previousCursorPosition_;
        if (delta.x != 0.0 || delta.y != 0.0) {
            look(static_cast<float>(delta.x), static_cast<float>(-delta.y));
        }
    }
    previousCursorPosition_ = current;
}

void FlyCameraController::releaseLookCapture(double x, double y) {
    sampleCursorPosition(x, y);
    updateLookCapture(false, true, false);
}

} // namespace realtimerenderingengine
