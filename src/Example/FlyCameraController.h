#pragma once

#include <Engine/Base/Camera.h>

namespace realtimerenderingengine {

class FlyCameraController {
public:
    explicit FlyCameraController(Camera& camera) : camera_(camera) {}

    // Intent axes are right, world up and forward.
    void move(const glm::vec3& intent, float deltaSeconds);
    void look(float horizontalDelta, float verticalDelta);
    void scroll(float verticalDelta);

private:
    Camera& camera_;
    float speed_ = 2.5f;
    float sensitivity_ = 0.1f;
};

} // namespace realtimerenderingengine
