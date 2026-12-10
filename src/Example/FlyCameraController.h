#pragma once

#include <Engine/Base/Camera.h>
#include <optional>

namespace realtimerenderingengine {

class FlyCameraController {
public:
    explicit FlyCameraController(Camera& camera) : camera_(camera) {}

    // Intent axes are right, world up and forward.
    void move(const glm::vec3& intent, float deltaSeconds);
    void look(float horizontalDelta, float verticalDelta);
    void scroll(float verticalDelta);
    // A press belongs to the same consumer until release, even if UI hover changes.
    bool updateLookCapture(bool buttonDown, bool inputAvailable, bool uiCapturesMouse);
    bool isLooking() const { return looking_; }
    void sampleCursorPosition(double x, double y);
    void releaseLookCapture(double x, double y);

private:
    Camera& camera_;
    float speed_ = 2.5f;
    float sensitivity_ = 0.1f;
    bool lookButtonWasDown_ = false;
    bool looking_ = false;
    std::optional<glm::dvec2> previousCursorPosition_;
};

} // namespace realtimerenderingengine
