#include <Editor/WorkbenchText.h>
#include "ViewerProjectReplay.h"
#include "ViewerSession.h"

#include <Application/Workspace.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Logger.h>
#include <Engine/Renderer/Renderer.h>
#include <GLFW/glfw3.h>
#include <imgui_impl_glfw.h>
#include <imgui_internal.h>
#include <array>
#include <cmath>
#include <stdexcept>

namespace realtimerenderingengine {
namespace {
struct Sample {
    const char* name;
    glm::ivec2 window;
    float scale;
    WorkspaceRect image;
};

// 独立于 Workspace 计算预期值。窗口和帧缓冲为真实尺寸，百分比只注入界面缩放。
const std::array samples{
    Sample{"hd", {1280, 720}, 1.f, {{212, 76}, {788, 482}}},
    Sample{"standard", {1440, 900}, 1.f, {{240, 76}, {880, 628}}},
    Sample{"scaled", {2160, 1350}, 1.5f, {{360, 114}, {1320, 942}}},
    Sample{"uhd", {3840, 2160}, 1.5f, {{360, 114}, {3000, 1752}}},
    Sample{"small", {720, 540}, 1.5f, {{0, 114}, {720, 387}}},
    Sample{"compact", {920, 640}, 1.f, {{0, 76}, {920, 538}}},
    Sample{"restored", {1280, 720}, 1.f, {{212, 76}, {788, 482}}}
};
constexpr unsigned steps = 7;
const unsigned panelStart = unsigned(samples.size()) * steps;
struct PanelSample {
    const char* name;
    glm::ivec2 window;
    float scale;
    WorkspacePanel panel;
    bool maximize;
};

const std::array panelSamples{
    PanelSample{"short-profiler", {1280, 400}, 1.f, WorkspacePanel::Profiler, false},
    PanelSample{"short-assets", {1920, 600}, 1.5f, WorkspacePanel::Assets, false},
    PanelSample{"narrow-console", {920, 640}, 1.f, WorkspacePanel::Console, true},
    PanelSample{"narrow-focus", {720, 540}, 1.5f, WorkspacePanel::Hierarchy, false}
};
constexpr unsigned panelSteps = 12;
const unsigned restoreFrame = panelStart + unsigned(panelSamples.size()) * panelSteps;

// 球体的北极带有 48 个面，此后每带 96 个。取赤道处第一个向前的三角形重心。
constexpr unsigned targetFace = 48 + 15 * 96;

std::string sizeText(glm::ivec2 size) {
    return std::to_string(size.x) + "x" + std::to_string(size.y);
}
}

float ViewerProjectReplay::uiScale() const {
    if (!dpiReplay_ || frame_ == restoreFrame) return 1.f;
    if (frame_ < panelStart) return samples.at(frame_ / steps).scale;
    return panelSamples.at((frame_ - panelStart) / panelSteps).scale;
}

void ViewerProjectReplay::replayDpi(ViewerSession& session, const RenderedFrame& frame, const ViewerWindowStatus& status,
    std::uint64_t selected, std::optional<std::uint32_t> face, const Workspace& workspace) {
    if (frame_ >= panelStart) {
        const auto relative = frame_ - panelStart;
        if (frame_ < restoreFrame && panelSamples[relative / panelSteps].panel == WorkspacePanel::Hierarchy &&
            relative % panelSteps >= 5) {
            const auto layout = workspace.layout(status);
            const auto* node = session.scene().findNode(selected);
            if (!node || face != targetFace || status.logicalSize != glm::ivec2(720, 540))
                throw std::runtime_error("Missing focus replay target");
            switch (relative % panelSteps) {
            case 5:
                if (!workspace.temporaryOpen || layout.visible.origin.x != 480)
                    throw std::runtime_error("Temporary panel did not cover the view center");
                ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_F, 0, GLFW_PRESS, 0);
                break;
            case 6: ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_F, 0, GLFW_RELEASE, 0); break;
            case 8: {
                // 验证聚焦后真正渲染的相机与可见区，不把请求帧尚未更新的图像算入结果。
                const auto clip = frame.view.viewProjection() * node->getTransform().worldMatrix()[3];
                const auto point = glm::vec2(360, 307.5f) + glm::vec2(360, -193.5f) * glm::vec2(clip) / clip.w;
                Logger::Info("Viewer narrow focus projected x=" + std::to_string(point.x) +
                    ", visible from x=" + std::to_string(layout.visible.origin.x));
                if (workspace.temporaryOpen || !layout.visible.contains(point) ||
                    glm::distance(point, glm::vec2(360, 307.5f)) > 1.f || frame.displayExtent != glm::ivec2(720, 387) ||
                    session.document().hasUnsavedChanges() || session.document().history().canUndo() ||
                    session.document().history().canRedo())
                    throw std::runtime_error("Narrow focus did not expose the selection or changed history");
                capture_ = "narrow-focus";
                break;
            }
            }
            return;
        }
        replayTemporaryPanel(workspace, status, selected, face);
        return;
    }
    const auto& sample = samples.at(frame_ / steps);
    const auto& image = sample.image;
    const auto layout = workspace.layout(status);
    const auto step = frame_ % steps;
    if (!step) {
        std::filesystem::remove(output_ / (std::string(sample.name) + ".ppm"));
        Logger::Info("Viewer DPI " + std::string(sample.name) + " window=" + sizeText(status.logicalSize) +
            ", framebuffer=" + sizeText(status.framebufferSize) + ", UI scale (injected)=" + std::to_string(status.uiScale) +
            ", logical=" + sizeText(glm::ivec2(glm::vec2(status.logicalSize) / status.uiScale)) +
            ", scene=" + sizeText(frame.sceneExtent) + ", display=" + sizeText(frame.displayExtent) +
            ", upscaler=" + upscalerModeText(frame.appliedUpscaler));
    }
    if (frame.requestedUpscaler == UpscalerMode::Taau && frame.appliedUpscaler != UpscalerMode::Taau)
        throw std::runtime_error("DPI replay did not apply requested TAAU.");
    if (status.logicalSize != sample.window || status.framebufferSize != sample.window || !(layout.image == image) ||
        frame.displayExtent != image.size || std::abs(ImGui::GetFontSize() - 14.f * sample.scale) > .01f ||
        std::abs(frame.view.projection[1][1] / frame.view.projection[0][0] - float(image.size.x) / image.size.y) > 1.e-5f)
        throw std::runtime_error("Unexpected DPI replay window, font, projection or scene bounds.");

    const auto* node = session.scene().findNode(session.initialSelection());
    if (!node || node->getMeshes().size() != 1) throw std::runtime_error("Missing DPI replay sphere.");
    const auto& geometry = node->getMeshes().front()->geometryAsset();
    if (!geometry) throw std::runtime_error("Missing CPU geometry for DPI replay.");
    switch (step) {
    case 0:
        ImGui_ImplGlfw_CursorPosCallback(window_, image.origin.x + 16, image.origin.y + 16);
        break;
    case 1:
    case 4:
        if (ImGui::GetIO().WantCaptureMouse) throw std::runtime_error("Panel covered the DPI replay target.");
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
        break;
    case 2:
        if (selected || face) throw std::runtime_error("Empty viewport did not clear the previous face.");
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
        break;
    case 3: {
        glm::vec3 center{0};
        for (unsigned corner = 0; corner < 3; ++corner)
            center += geometry->vertices.at(geometry->indices.at(3 * targetFace + corner)).position / 3.f;
        const auto clip = frame.view.viewProjection() * node->getTransform().worldMatrix() * glm::vec4(center, 1);
        const auto x = image.origin.x + (.5f + .5f * clip.x / clip.w) * image.size.x;
        const auto y = image.origin.y + (.5f - .5f * clip.y / clip.w) * image.size.y;
        ImGui_ImplGlfw_CursorPosCallback(window_, x, y);
        Logger::Info("Viewer DPI click=" + std::to_string(x) + "," + std::to_string(y));
        break;
    }
    case 5:
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
        break;
    case 6:
        Logger::Info("Viewer DPI selected node=" + std::to_string(selected) + ", face=" +
            (face ? std::to_string(*face) : "none"));
        if (node->getId() != selected || face != targetFace || session.document().history().canUndo())
            throw std::runtime_error("DPI replay selected the wrong node or face, or changed the project.");
        capture_ = sample.name;
        break;
    }
}

void ViewerProjectReplay::replayTemporaryPanel(const Workspace& workspace, const ViewerWindowStatus& status,
    std::uint64_t selected, std::optional<std::uint32_t> face) {
    const auto active = [](const char* name) {
        auto* window = ImGui::FindWindowByName(name);
        return window && window->Active;
    };
    if (frame_ == restoreFrame) {
        if (!active("Assets") || !active("Hierarchy") || !active("Inspector") ||
            !(workspace.layout(status).image == samples.front().image))
            throw std::runtime_error("Temporary panels changed the previous dock layout.");
        Logger::Info("Viewer temporary panels dismissed. Restored the original docks and active tabs.");
        capture_ = "panels-restored";
        return;
    }
    const auto& sample = panelSamples.at((frame_ - panelStart) / panelSteps);
    if (status.logicalSize != sample.window || status.framebufferSize != sample.window)
        throw std::runtime_error("Wrong window size for temporary panel replay.");
    const auto* panel = panelKey(sample.panel);
    if ((frame_ - panelStart) % panelSteps == 0)
        std::filesystem::remove(output_ / (std::string(sample.name) + ".ppm"));
    const auto key = [&](int code, int action) { ImGui_ImplGlfw_KeyCallback(window_, code, 0, action, 0); };
    const auto activate = [&](const char* windowName, const char* label) {
        if (!active(windowName)) throw std::runtime_error("Missing panel control.");
        ImGui::ActivateItemByID(ImGui::FindWindowByName(windowName)->GetID(uiText(label)));
    };
    switch ((frame_ - panelStart) % panelSteps) {
    case 0:
        if (sample.maximize) key(GLFW_KEY_M, GLFW_PRESS);
        break;
    case 1:
        if (workspace.maximized != sample.maximize) throw std::runtime_error("Unexpected M state.");
        if (sample.maximize) key(GLFW_KEY_M, GLFW_RELEASE);
        if (sample.panel == WorkspacePanel::Profiler) activate("Workspace status", "Profiler");
        else activate("Workspace header", "Layout");
        break;
    case 2:
        if (sample.panel != WorkspacePanel::Profiler) {
            const auto& stack = ImGui::GetCurrentContext()->OpenPopupStack;
            if (stack.empty() || !stack.back().Window) throw std::runtime_error("Missing Layout menu.");
            ImGui::ActivateItemByID(stack.back().Window->GetID(uiText(panel)));
        }
        break;
    case 5:
        Logger::Info("Viewer temporary " + std::string(sample.name) + " active=" +
            std::to_string(active(panel)) + ", maximized=" + std::to_string(workspace.maximized));
        if (!active(panel) || !workspace.temporaryOpen || workspace.maximized)
            throw std::runtime_error("Requested temporary panel was not visible.");
        capture_ = sample.name;
        // 点左侧面板内边距。避开资产卡本身的选择行为，底下的场景空白原本会清除面选择。
        ImGui_ImplGlfw_CursorPosCallback(window_, 2, status.logicalSize.y - 60);
        break;
    case 6: ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0); break;
    case 7:
        if (!selected || face != targetFace) throw std::runtime_error("Covered viewport received the panel click.");
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
        break;
    case 9:
        if (!selected || face != targetFace) throw std::runtime_error("Panel release changed the selected face.");
        key(GLFW_KEY_ESCAPE, GLFW_PRESS);
        break;
    case 10: key(GLFW_KEY_ESCAPE, GLFW_RELEASE); break;
    case 11:
        if (active(panel) || workspace.temporaryOpen || glfwWindowShouldClose(window_) ||
            workspace.group(DockRegion::Bottom).active != WorkspacePanel::Assets)
            throw std::runtime_error("Escape did not dismiss just the temporary panel.");
        break;
    }
}

bool ViewerProjectReplay::advanceDpiReplay() {
    ++frame_;
    if (frame_ > restoreFrame) {
        if (written_ != samples.size() + panelSamples.size() + 1)
            throw std::runtime_error("Incomplete DPI window captures.");
        return true;
    }
    glm::ivec2 size;
    if (frame_ < panelStart) {
        if (frame_ % steps) return false;
        size = samples.at(frame_ / steps).window;
    } else if (frame_ < restoreFrame) {
        if ((frame_ - panelStart) % panelSteps) return false;
        size = panelSamples.at((frame_ - panelStart) / panelSteps).window;
    } else size = samples.front().window;
    glfwSetWindowSize(window_, size.x, size.y);
    return false;
}

}
