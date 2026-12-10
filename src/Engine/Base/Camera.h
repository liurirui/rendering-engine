#ifndef CAMERA_H
#define CAMERA_H

#include "Constants.h"
#include <cstdint>
#include <glm/glm.hpp>

NAMESPACE_START

struct CameraView {
    glm::mat4 view{1.0f};
    glm::mat4 projection{1.0f};
    glm::vec3 position{0.0f};
    std::uint64_t cameraId = 0; // Process-local identity of the camera that produced this view.

    glm::mat4 viewProjection() const { return projection * view; }
    // Screen coordinates are relative to the top-left of the displayed image.
    bool screenRay(const glm::vec2& point, const glm::vec2& viewportSize,
        glm::vec3& origin, glm::vec3& direction) const;
};

class Camera {
public:
    Camera(glm::vec3 position = glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3 up = glm::vec3(0.0f, 1.0f, 0.0f),
        float yaw = -90.0f, float pitch = 0.0f);

    glm::mat4 GetViewMatrix() const;
    CameraView getView(float aspectRatio) const;

    const glm::vec3& position() const { return position_; }
    const glm::vec3& forward() const { return forward_; }
    const glm::vec3& right() const { return right_; }
    const glm::vec3& worldUp() const { return worldUp_; }
    float yaw() const { return yaw_; }
    float pitch() const { return pitch_; }
    float verticalFov() const { return verticalFov_; }
    void setPosition(const glm::vec3& position) { position_ = position; }
    void setOrientation(float yawDegrees, float pitchDegrees);
    void setVerticalFov(float degrees) { verticalFov_ = degrees; }

private:
    // A new object gets a new identity. Assigning a pose preserves the destination camera's identity.
    struct Identity {
        Identity() noexcept;
        Identity(const Identity&) noexcept : Identity() {}
        Identity& operator=(const Identity&) noexcept { return *this; }
        std::uint64_t value;
    } identity_;

    glm::vec3 position_;
    glm::vec3 worldUp_;
    glm::vec3 forward_;
    glm::vec3 right_;
    glm::vec3 up_;
    float yaw_ = 0.0f;
    float pitch_ = 0.0f;
    float verticalFov_ = 45.0f;
};

NAMESPACE_END

#endif
