#pragma once

#include <Engine/Base/Camera.h>
#include <optional>

namespace realtimerenderingengine {

class FlyCameraController {
public:
    explicit FlyCameraController(Camera& camera) : camera_(camera) {}

    // 输入意图的三个轴依次为向右、世界向上和向前。
    void move(const glm::vec3& intent, float deltaSeconds);
    void look(float horizontalDelta, float verticalDelta);
    void scroll(float verticalDelta);
    // 按下时确定输入归属，直到释放前都交给同一接收方，即使鼠标已移入或移出界面。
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

} // 命名空间 realtimerenderingengine 结束
