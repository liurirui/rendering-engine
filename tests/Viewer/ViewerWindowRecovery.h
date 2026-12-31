#pragma once

#include "ViewerReplayDriver.h"
#include <Application/ViewerPresentation.h>
#include <cstdint>
#include <filesystem>
#include <vector>

struct GLFWwindow;

namespace realtimerenderingengine {

class VulkanRenderContext;

struct RecoverySwapchainImages {
    std::uint32_t actual, minimum, maximum;
};

// 在本项目的正式窗口验证恢复。通过 GLFW 操作该窗口，单调时钟输入可复现。
class ViewerWindowRecovery final : public ViewerReplayDriver {
public:
    ViewerWindowRecovery(GLFWwindow* window, const std::filesystem::path& evidence, RenderContext& context);
    double frameTime(ViewerSession&) override;
    void observeMinimizedWindow() override;
    void afterEditorDraw(const ReplayEditorFrame&) override;
    bool wantsPixels() const override { return true; }
    bool afterPresent(const ReplayPresentation& frame) override;

private:
    bool checkFrame(const ReplayPresentation& frame, std::string_view expectedMode, RecoverySwapchainImages swapchain);
    GLFWwindow* window_;
    std::filesystem::path evidence_;
    VulkanRenderContext* vulkan_ = nullptr;
    unsigned frame_ = 0;
    unsigned observedMinimizations_ = 0;
    std::uint32_t originalImages_ = 0;
    std::uint32_t originalMinimum_ = 0;
    unsigned capturedFrames_ = 0;
    glm::vec2 markerUv_{0.f};
};

}
