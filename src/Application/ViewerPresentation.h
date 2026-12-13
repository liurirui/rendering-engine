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
    glm::ivec2 logicalSize{0};
    glm::ivec2 framebufferSize{0};
};

}
