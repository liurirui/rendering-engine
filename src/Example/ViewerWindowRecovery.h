#pragma once

#include <Application/ViewerPresentation.h>
#include <cstdint>
#include <filesystem>
#include <vector>

struct GLFWwindow;

namespace realtimerenderingengine {

struct RecoverySwapchainImages {
    std::uint32_t actual, minimum, maximum;
};

// 在本项目的正式窗口验证恢复。通过 GLFW 操作该窗口，单调时钟输入可复现。
class ViewerWindowRecovery {
public:
    ViewerWindowRecovery(GLFWwindow* window, const std::filesystem::path& evidence, bool vulkan);
    double frameTime() const;
    void observeMinimizedWindow();
    void afterEditorDraw();
    bool afterPresent(const ViewerWindowStatus& status, float sceneSeconds, bool vsync, std::string_view expectedMode,
        const std::vector<std::uint8_t>* rgb, RecoverySwapchainImages swapchain = {});
    unsigned frame() const { return frame_; }
    std::uint32_t originalSwapchainImages() const { return originalImages_; }

private:
    GLFWwindow* window_;
    std::filesystem::path evidence_;
    bool vulkan_;
    unsigned frame_ = 0;
    unsigned observedMinimizations_ = 0;
    std::uint32_t originalImages_ = 0;
    std::uint32_t originalMinimum_ = 0;
    unsigned capturedFrames_ = 0;
    glm::vec2 markerUv_{0.f};
};

}
