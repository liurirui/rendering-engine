#ifndef CAMERA_H
#define CAMERA_H

#include "Constants.h"
#include <cstdint>
#include <optional>
#include <glm/glm.hpp>

NAMESPACE_START

struct CameraView {
    glm::mat4 view{1.0f};
    glm::mat4 projection{1.0f};
    glm::vec3 position{0.0f};
    std::uint64_t cameraId = 0; // 生成此视图的相机标识，仅在当前进程内有效。

    glm::mat4 viewProjection() const { return projection * view; }
    // 引擎透视投影的实际近裁面。渲染器可在保证没有近景时收紧深度范围。
    float projectionNear() const { return projection[3][2] / (projection[2][2] - 1.f); }
    // 三轴均使用引擎的 [-1,1] 裁剪后坐标，Y 向上。
    std::optional<glm::vec3> worldPointFromNdc(const glm::vec3& ndc) const;
    // point 与 viewportSize 使用显示图像的连续像素坐标，左上为原点，Y 向下，不裁剪越界点。
    // 成功时返回世界空间近平面起点和指向远平面的单位方向。宽高非正或反投影失败时返回 false。
    bool screenRay(const glm::vec2& point, const glm::vec2& viewportSize,
        glm::vec3& origin, glm::vec3& direction) const;
};

class Camera {
public:
    static constexpr float nearPlane = .1f;
    static constexpr float farPlane = 1000.f;

    Camera(glm::vec3 position = glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3 up = glm::vec3(0.0f, 1.0f, 0.0f),
        float yaw = -90.0f, float pitch = 0.0f);

    glm::mat4 GetViewMatrix() const;
    CameraView getView(float aspectRatio, float clipNear = nearPlane) const;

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
    // 新建相机会分配新标识。赋值更新姿态时保留目标相机的标识。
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
