#include "ViewerWindowRecovery.h"
#include <Editor/WorkbenchText.h>

#include <Engine/Base/Logger.h>
#ifdef RENDER_ENGINE_VULKAN
#include <RHI/Vulkan/VulkanRenderContext.h>
#include <algorithm>
#endif
#include <GLFW/glfw3.h>
#include <imgui_internal.h>
#include <array>
#include <fstream>
#include <stdexcept>

namespace realtimerenderingengine {
namespace {
constexpr std::array<int, 3> markerRgb{128, 64, 192};
constexpr std::array sceneTimes{0.f, .25f, .5f, .5f, .5f};
const std::array<glm::ivec2, 2> restoredSizes{{{960, 540}, {706, 492}}};

std::filesystem::path framePath(const std::filesystem::path& directory, unsigned frame) {
    return directory / ("frame-" + std::to_string(frame) + ".ppm");
}
}

ViewerWindowRecovery::ViewerWindowRecovery(GLFWwindow* window, const std::filesystem::path& evidence, RenderContext& context)
    : window_(window), evidence_(evidence) {
#ifdef RENDER_ENGINE_VULKAN
    vulkan_ = dynamic_cast<VulkanRenderContext*>(&context);
#else
    (void)context;
#endif
    ImGui::GetIO().IniFilename = nullptr;
    std::filesystem::create_directories(evidence_);
    for (unsigned frame = 0; frame < sceneTimes.size(); ++frame)
        std::filesystem::remove(framePath(evidence_, frame));
}

double ViewerWindowRecovery::frameTime(ViewerSession&) {
    // 恢复首帧的墙钟跨越停顿，只有宿主确实挂起过会话才会保留 .5 场景秒。
    constexpr std::array times{0., .25, .5, 15., 30.};
    return times.at(frame_);
}

void ViewerWindowRecovery::observeMinimizedWindow() {
    if (glfwGetWindowAttrib(window_, GLFW_ICONIFIED) != GLFW_TRUE) return;
    if (frame_ < 3 || frame_ > 4 || observedMinimizations_ != frame_ - 3) return;
    const auto size = restoredSizes.at(observedMinimizations_);
    ++observedMinimizations_;
    Logger::Info("Viewer recovery observed iconified window. cycle=" + std::to_string(observedMinimizations_));
    glfwRestoreWindow(window_);
    glfwSetWindowSize(window_, size.x, size.y);
}

void ViewerWindowRecovery::afterEditorDraw(const ReplayEditorFrame&) {
    auto* panel = ImGui::FindWindowByName("Rendering");
    if (!panel) throw std::runtime_error("Viewer recovery did not draw the workbench.");
    if (frame_ == 0) ImGui::ActivateItemByID(panel->GetID(uiText("Window presentation")));
    if (frame_ == 1) ImGui::ActivateItemByID(panel->GetID(uiText("VSync")));

    const auto size = ImGui::GetIO().DisplaySize;
    const ImVec2 centre(size.x - 36.f, 24.f);
    ImGui::GetForegroundDrawList()->AddRectFilled({centre.x - 12.f, centre.y - 12.f},
        {centre.x + 12.f, centre.y + 12.f}, IM_COL32(markerRgb[0], markerRgb[1], markerRgb[2], 255));
    markerUv_ = {centre.x / size.x, centre.y / size.y};
}

bool ViewerWindowRecovery::afterPresent(const ReplayPresentation& frame) {
    if (!frame.displayed) throw std::runtime_error("Viewer recovery did not present its scene.");
#ifdef RENDER_ENGINE_VULKAN
    if (vulkan_) {
        const auto attachment = vulkan_->windowAttachment();
        const auto modes = vulkan_->windowPresentModes();
        const char* expected = "FIFO";
        if (frame_ >= 3) {
            if (std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_IMMEDIATE_KHR) != modes.end()) expected = "Immediate";
            else if (std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_MAILBOX_KHR) != modes.end()) expected = "Mailbox";
        }
        // 请求在下次获取前生效。本帧核对刚刚呈现的交换链，不能提前读下一帧状态。
        if (frame_ == 2) vulkan_->requestWindowImageCount(originalImages_ + 1);
        if (frame_ == 3) vulkan_->requestWindowImageCount(0);
        return checkFrame(frame, expected, {attachment.imageCount, attachment.minimumImages, attachment.maximumImages});
    }
#endif
    if (!frame.pixels) throw std::runtime_error("OpenGL recovery did not capture its window.");
    return checkFrame(frame, frame_ < 3 ? "Requested interval 1" : "Requested interval 0", {});
}

bool ViewerWindowRecovery::checkFrame(const ReplayPresentation& frame, std::string_view expectedMode,
    RecoverySwapchainImages swapchain) {
    const auto& status = frame.window;
    const auto sceneSeconds = frame.sceneTime;
    const auto vsync = frame.vsync;
    const auto* rgb = frame.pixels;
    const auto width = status.framebufferSize.x;
    const auto height = status.framebufferSize.y;
    Logger::Info("Viewer recovery frame=" + std::to_string(frame_) + ", backend=" + std::string(status.backend) +
        ", mode=" + std::string(status.presentMode) + ", expected mode=" + std::string(expectedMode) +
        ", scene seconds=" + std::to_string(sceneSeconds) +
        ", logical=" + std::to_string(status.logicalSize.x) + "x" + std::to_string(status.logicalSize.y) +
        ", framebuffer=" + std::to_string(width) + "x" + std::to_string(height) +
        ", fps=" + std::to_string(status.presentationFps) +
        ", images=" + std::to_string(swapchain.actual) + ", VSync requested=" + std::to_string(vsync));
    if (!vulkan_ && (frame_ == 0 || frame_ >= 3) && status.presentationFps != 0.)
        throw std::runtime_error("Viewer recovery included a suspended interval.");
    if (sceneSeconds != sceneTimes.at(frame_) || vsync != (frame_ < 2))
        throw std::runtime_error("Viewer recovery did not retain clock and workbench control state.");
    if (status.presentMode != expectedMode)
        throw std::runtime_error("Viewer recovery did not apply the expected presentation mode.");
    int framebufferWidth, framebufferHeight;
    glfwGetFramebufferSize(window_, &framebufferWidth, &framebufferHeight);
    if (width <= 0 || height <= 0 || width != framebufferWidth || height != framebufferHeight ||
        (frame_ >= 3 && (observedMinimizations_ != frame_ - 2 || status.logicalSize != restoredSizes.at(frame_ - 3))))
        throw std::runtime_error("Viewer recovery did not observe actual iconification and requested bounds.");
    if (rgb) {
        const auto x = static_cast<int>(markerUv_.x * width);
        const auto y = static_cast<int>(markerUv_.y * height);
        const auto pixel = (std::size_t(y) * width + x) * 3;
        if (rgb->size() != std::size_t(width) * height * 3)
            throw std::runtime_error("Viewer recovery did not read the actual window dimensions.");
        for (std::size_t channel = 0; channel < markerRgb.size(); ++channel) {
            if (std::abs(int(rgb->at(pixel + channel)) - markerRgb[channel]) > 1)
                throw std::runtime_error("Viewer recovery lost workbench pixels.");
        }
        std::ofstream output(framePath(evidence_, frame_), std::ios::binary);
        output << "P6\n" << width << " " << height << "\n255\n";
        output.write(reinterpret_cast<const char*>(rgb->data()), static_cast<std::streamsize>(rgb->size()));
        output.close();
        if (!output) throw std::runtime_error("Could not write Viewer recovery window evidence.");
        ++capturedFrames_;
    }

    if (vulkan_ && frame_ == 0) {
        originalImages_ = swapchain.actual;
        originalMinimum_ = swapchain.minimum;
    }
    if (vulkan_ && frame_ == 3) {
        if (!swapchain.maximum || originalImages_ < swapchain.maximum) {
            if (swapchain.minimum <= originalImages_ || swapchain.actual < swapchain.minimum)
                throw std::runtime_error("Vulkan recovery did not recreate with more swapchain images.");
            Logger::Info("Vulkan recovery swapchain image increase verified.");
        } else {
            Logger::Info("Vulkan recovery swapchain image increase not covered: surface limit=" +
                std::to_string(swapchain.maximum));
        }
    }
    if (vulkan_ && frame_ == 4 && swapchain.minimum != originalMinimum_)
        throw std::runtime_error("Vulkan recovery did not restore the default swapchain minimum.");
    if (frame_ == 2 || frame_ == 3) glfwIconifyWindow(window_);
    if (++frame_ != sceneTimes.size()) return false;
    Logger::Info("Viewer recovery window pixel frames=" + std::to_string(capturedFrames_) + "/" +
        std::to_string(sceneTimes.size()) + (capturedFrames_ == sceneTimes.size() ? "" : "; surface transfer unavailable"));
    return true;
}

}
