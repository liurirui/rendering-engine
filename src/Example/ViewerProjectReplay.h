#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <optional>
#include <string_view>
#include <vector>
#include <glm/vec3.hpp>

struct GLFWwindow;

namespace realtimerenderingengine {

class ViewerSession;
class Workspace;
struct RenderedFrame;
struct ViewerWindowStatus;
class Mesh;

namespace viewer_project_replay {
inline constexpr std::string_view sphereName = "Dielectric | Roughness 91%";
inline const glm::vec3 savedColor{.875f, .375f, .1875f};
}

void prepareViewerReplayInput(GLFWwindow* window);

// 通过正在呈现的工作台控件重放编辑。图像来自实际 GLFW 窗口。
class ViewerProjectReplay {
public:
    ViewerProjectReplay(GLFWwindow* window, const std::filesystem::path& output, bool dpiReplay);
    float uiScale() const;
    double frameTime() const { return double(frame_) * .25; }
    bool wantsPixels() const { return capture_ != nullptr; }
    void beforeImports(ViewerSession& session);
    void afterEditorDraw(ViewerSession& session, const RenderedFrame& rendered,
        const ViewerWindowStatus& status, float scale, std::uint64_t selected,
        std::optional<std::uint32_t> face, const Workspace& workspace);
    bool afterPresent(const ViewerWindowStatus& status, const std::vector<std::uint8_t>* rgb);

private:
    void replayDpi(ViewerSession& session, const RenderedFrame& frame, const ViewerWindowStatus& status,
        std::uint64_t selected, std::optional<std::uint32_t> face, const Workspace& workspace);
    bool advanceDpiReplay();
    void replayTemporaryPanel(const Workspace& workspace, const ViewerWindowStatus& status,
        std::uint64_t selected, std::optional<std::uint32_t> face);
    bool dpiReplay_ = false;
    void replayDock(unsigned step, const Workspace& workspace, const RenderedFrame& rendered);
    bool dockComplete_ = false;
    std::uint32_t redControl() const;
    void expectProject(ViewerSession& session, std::string_view scene);
    void noteSize(const ViewerWindowStatus& status) const;

    GLFWwindow* window_;
    std::filesystem::path output_;
    unsigned frame_ = 0;
    std::uint64_t generation_ = 0;
    std::uint64_t originalSelection_ = 0, attachedNode_ = 0;
    Mesh* sphere_ = nullptr;
    const char* capture_ = nullptr;
    unsigned captures_ = 0, written_ = 0;
    double pausedAt_ = 0.;
    float scaleBeforeDrag_ = 0.f;
    float previousFov_ = 0.f;
};

}
