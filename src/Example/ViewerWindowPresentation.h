#pragma once

#include <Application/ViewerPresentation.h>
#include <GLFW/glfw3.h>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <thread>
#include <vector>

namespace realtimerenderingengine {

enum class ViewerWorkbenchSmoke { None, Controls, WindowColor, SrgbWindowColor };
inline constexpr int viewerDiagnosticUnavailable = 77;

enum class ModelReplay { None, CancelAndRetry, Close, CloseWithUi };

struct ViewerWindowReplay {
    bool clock = false;
    std::filesystem::path recoveryDirectory;
    bool recoverWindow() const { return !recoveryDirectory.empty(); }
    ModelReplay model = ModelReplay::None;
    bool hasModelReplay() const { return model != ModelReplay::None; }
    std::optional<unsigned> tick;
    std::filesystem::path snapshot;
    std::filesystem::path projectTrace;
    std::filesystem::path lightingTrace;
    bool dpiReplay = false;
    std::filesystem::path workspaceDirectory;
};

class EditorUI;
class Renderer;
// 在当前帧已提交且下一帧尚未开始时调用。只消费本次建图实际收到的 SSR 请求。
void collectViewerMeasurements(Renderer& renderer, EditorUI& editor, bool measuredReflections, const char* backend);

class Workspace;
std::filesystem::path openViewerWorkspace(Workspace& workspace, const ViewerWindowReplay& replay, bool diagnostic);
void saveViewerWorkspace(const Workspace& workspace, const std::filesystem::path& file);

void writeViewerWindowSnapshot(const std::filesystem::path& path, glm::ivec2 size,
    const std::vector<std::uint8_t>& rgb);

// 仅统计窗口成功呈现之间的墙钟间隔，不使用回放场景时间，也不推测 CPU 或 GPU 耗时。
class ViewerCadence {
public:
    void presented(double now) {
        if (!start_) {
            start_ = now;
            return;
        }
        ++intervals_;
        const auto elapsed = now - *start_;
        if (elapsed >= .25) {
            fps = intervals_ / elapsed;
            start_ = now;
            intervals_ = 0;
        }
    }

    double fps = 0.;
private:
    std::optional<double> start_;
    unsigned intervals_ = 0;
};

inline ViewerWindowStatus viewerWindowStatus(GLFWwindow* window, std::string_view backend, std::string_view presentMode,
    int framebufferWidth, int framebufferHeight) {
    ViewerWindowStatus status{backend, presentMode, {}, {framebufferWidth, framebufferHeight}};
    glfwGetWindowSize(window, &status.logicalSize.x, &status.logicalSize.y);
    return status;
}

inline void limitViewerFrameRate(double frameStart, int framesPerSecond) {
    if (framesPerSecond <= 0) return;
    // 以包含 GPU 等待与呈现的实际帧时计算剩余秒数，保留本帧已经等待的时间。
    const auto remaining = 1. / framesPerSecond - (glfwGetTime() - frameStart);
    if (remaining > 0.) std::this_thread::sleep_for(std::chrono::duration<double>(remaining));
}

}
