#pragma once

#include <glm/vec2.hpp>
#include <string_view>

namespace realtimerenderingengine {

struct ViewerPresentationSettings {
    static constexpr int maximumFrameLimit = 1000;
    bool vsync = true;
    int frameLimit = 0; // 每秒最多呈现的帧数，零表示不限帧。
};

struct ViewerWindowStatus {
    std::string_view backend;
    std::string_view presentMode;
    // GLFW 客户区和指针使用同一套窗口坐标，未必等于帧缓冲像素。
    glm::ivec2 logicalSize{0};
    glm::ivec2 framebufferSize{0};
    // 最近一个窗口呈现采样区间的平均帧率，首帧和暂停恢复时尚无可用值。
    double presentationFps = 0.;
    // 一个工作台逻辑像素占用的窗口单位，独立于 GLFW 的帧缓冲比例。
    float uiScale = 1.f;
};

}
