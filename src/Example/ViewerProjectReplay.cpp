#include "ViewerProjectReplay.h"
#include "ViewerSession.h"
#include "ViewerWindowPresentation.h"

#include <Engine/Base/Logger.h>
#include <Engine/Renderer/Renderer.h>
#include <imgui_impl_glfw.h>
#include <imgui_internal.h>
#include <algorithm>
#include <array>
#include <stdexcept>

namespace realtimerenderingengine {
namespace {
constexpr char editor[] = "Render Engine Editor";
constexpr float editedRed = .125f;
constexpr std::array shots{"selected", "edited", "cancel-close", "undone", "fog",
    "motion", "character", "playing", "resized", "returned"};

void require(bool success, const char* failure) {
    if (!success) throw std::runtime_error(failure);
}

ImGuiWindow& panel() {
    auto* window = ImGui::FindWindowByName(editor);
    if (!window) throw std::runtime_error("Viewer project replay cannot find its Editor panel.");
    return *window;
}

void activate(const char* text) {
    ImGui::ActivateItemByID(panel().GetID(text));
}

void chooseScene(const char* label) {
    auto& stack = ImGui::GetCurrentContext()->OpenPopupStack;
    require(!stack.empty() && stack.back().Window, "Viewer scene picker did not open.");
    ImGui::ActivateItemByID(stack.back().Window->GetID(label));
}

const ModelPlaybackState& characterState(ViewerSession& session) {
    const auto* player = session.scene().modelPlayback(session.initialSelection());
    require(player && player->state().sample.first, "Viewer character replay lost its source clip.");
    return player->state();
}

SceneNode* savedSphere(Scene& scene) {
    const auto nodes = scene.getMeshNodes();
    const auto found = std::find_if(nodes.begin(), nodes.end(), [](const SceneNode* node) {
        return node->GetName() == viewer_project_replay::sphereName;
    });
    return found == nodes.end() ? nullptr : *found;
}

bool hasSavedColor(const Mesh& mesh) {
    return mesh.materialInstance && mesh.materialInstance->overrides.find("baseColor") &&
        mesh.resolvedMaterial().diffuseColor == viewer_project_replay::savedColor;
}
}

ViewerProjectReplay::ViewerProjectReplay(GLFWwindow* window, const std::filesystem::path& output)
    : window_(window), output_(output) {
    ImGui::GetIO().IniFilename = nullptr;
    std::filesystem::create_directories(output_);
    for (const auto* name : shots) std::filesystem::remove(output_ / (std::string(name) + ".ppm"));
}

std::uint32_t ViewerProjectReplay::redControl() const {
    const int scope = static_cast<int>(MaterialScope::Instance);
    auto id = ImHashData(&scope, sizeof(scope), panel().GetID(sphere_));
    id = ImHashStr("baseColor", 0, id);
    id = ImHashStr("Base Color", 0, id);
    return ImHashStr("##X", 0, id);
}

void ViewerProjectReplay::expectProject(ViewerSession& session, std::string_view scene) {
    const auto generation = session.scene().getInstanceId();
    require(session.sceneEntry().id == scene && generation != generation_ && !session.document().hasUnsavedChanges() &&
        !session.document().history().canUndo(), "Viewer did not publish the clean target scene.");
    generation_ = generation;
    Logger::Info("Viewer project replay scene=" + std::string(scene) + ", generation=" + std::to_string(generation));
}

void ViewerProjectReplay::noteSize(const ViewerWindowStatus& status) const {
    const auto scale = ImGui::GetIO().DisplayFramebufferScale;
    Logger::Info("Viewer project replay logical=" + std::to_string(status.logicalSize.x) + "x" + std::to_string(status.logicalSize.y) +
        ", framebuffer=" + std::to_string(status.framebufferSize.x) + "x" + std::to_string(status.framebufferSize.y) +
        ", DPI scale=" + std::to_string(scale.x) + "x" + std::to_string(scale.y));
}

void ViewerProjectReplay::afterEditorDraw(ViewerSession& session, const RenderedFrame& rendered, const ViewerWindowStatus& status) {
    capture_ = nullptr;
    switch (frame_) {
    case 0:
        expectProject(session, "pbr");
        noteSize(status);
        ImGui::SetWindowPos(editor, {0, 0});
        ImGui::SetWindowSize(editor, {420, 600});
        break;
    case 1: {
        const auto* target = savedSphere(session.scene());
        require(target && target->getId() != session.initialSelection() && target->getMeshes().size() == 1,
            "Viewer material replay could not find another sphere to click.");
        sphere_ = target->getMeshes().front().get();
        require(hasSavedColor(*sphere_), "The Viewer did not cold-open the saved project color override.");
        Logger::Info("Viewer project replay cold-opened saved red=" + std::to_string(viewer_project_replay::savedColor.r));
        const auto position = target->getTransform().worldMatrix()[3];
        const auto clip = rendered.view.viewProjection() * position;
        const auto size = ImGui::GetIO().DisplaySize;
        const ImVec2 point((.5f + .5f * clip.x / clip.w) * size.x, (.5f - .5f * clip.y / clip.w) * size.y);
        require(clip.w > 0.f && point.x > panel().Rect().Max.x && point.x < size.x && point.y > 0.f && point.y < size.y,
            "Viewer material replay target is outside the free viewport.");
        Logger::Info("Viewer project replay viewport click=" + std::to_string(point.x) + "," + std::to_string(point.y));
        ImGui_ImplGlfw_CursorEnterCallback(window_, GLFW_TRUE);
        ImGui_ImplGlfw_CursorPosCallback(window_, point.x, point.y);
        break;
    }
    case 2:
        require(!ImGui::GetIO().WantCaptureMouse, "Viewer panel intercepted the viewport click.");
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
        break;
    case 3:
        capture_ = "selected";
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
        ImGui::ActivateItemByID(redControl());
        GImGui->NavNextActivateFlags = ImGuiActivateFlags_PreferInput;
        break;
    case 4:
        require(ImGui::TempInputIsActive(redControl()), "The selected material color did not accept input.");
        for (const char character : std::string_view(".125")) ImGui_ImplGlfw_CharCallback(window_, character);
        break;
    case 5:
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_ENTER, 0, GLFW_PRESS, 0);
        break;
    case 6: {
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_ENTER, 0, GLFW_RELEASE, 0);
        const glm::vec3 expected(editedRed, viewer_project_replay::savedColor.g, viewer_project_replay::savedColor.b);
        require(sphere_->resolvedMaterial().diffuseColor == expected && session.document().history().canUndo(),
            "Viewer color control edited the wrong sphere or did not create undo history.");
        Logger::Info("Viewer project replay edited red=" + std::to_string(expected.r));
        capture_ = "edited";
        ImGui::SetWindowCollapsed(editor, true);
        glfwSetWindowShouldClose(window_, GLFW_TRUE);
        break;
    }
    case 7: {
        auto* popup = ImGui::FindWindowByName("Unsaved project");
        require(popup && popup->Active, "Closing a dirty Viewer with a collapsed Editor did not show confirmation.");
        capture_ = "cancel-close";
        ImGui::ActivateItemByID(popup->GetID("Cancel"));
        break;
    }
    case 8:
        require(session.scene().getInstanceId() == generation_ && session.document().hasUnsavedChanges(),
            "Cancel closed or changed the original Viewer project.");
        Logger::Info("Viewer project replay cancelled dirty close.");
        ImGui::SetWindowCollapsed(editor, false);
        break;
    case 9: activate("Undo"); break;
    case 10:
        require(hasSavedColor(*sphere_) && !session.document().hasUnsavedChanges() &&
            session.document().history().canRedo(), "Viewer Undo did not return to the loaded save point.");
        Logger::Info("Viewer project replay undo restored red=" + std::to_string(viewer_project_replay::savedColor.r));
        break;
    case 11: capture_ = "undone"; activate("Scene"); break;
    case 12: chooseScene("Local fog"); break;
    // 选择项由下一帧控件消费，再由宿主在随后的获取边界发布新项目。
    case 14:
        expectProject(session, "local-fog");
        require(rendered.sceneFog == SceneFogStatus::Froxel || rendered.froxelFog.fallback != FroxelFogFallback::None,
            "Viewer local fog did not render or report its fallback.");
        Logger::Info(std::string("Viewer project replay fog=") + sceneFogStatusText(rendered.sceneFog));
        capture_ = "fog";
        activate("Scene");
        break;
    case 15: chooseScene("Motion"); break;
    case 17: expectProject(session, "motion"); capture_ = "motion"; activate("Scene"); break;
    case 18: chooseScene("Vampire"); break;
    case 20: expectProject(session, "character"); capture_ = "character"; activate("Play"); break;
    case 21: {
        const auto& state = characterState(session);
        require(state.playing && state.sample.first->seconds == .5,
            "Viewer Play did not start at the character's initial source time.");
        break;
    }
    case 22: {
        const auto& state = characterState(session);
        require(state.playing && state.sample.first->seconds == .75, "Viewer play did not reach .75 source seconds.");
        Logger::Info("Viewer project replay played to source seconds=" + std::to_string(state.sample.first->seconds));
        capture_ = "playing";
        activate("Pause");
        break;
    }
    case 23: {
        const auto& state = characterState(session);
        require(!state.playing && state.sample.first->seconds == 1.,
            "Viewer Pause did not retain the current source time.");
        pausedAt_ = state.sample.first->seconds;
        previousFov_ = session.camera().verticalFov();
        ImGui_ImplGlfw_ScrollCallback(window_, 0., 3.);
        glfwSetWindowSize(window_, 930, 570);
        break;
    }
    case 24: {
        const auto& state = characterState(session);
        require(!state.playing && state.sample.first->seconds == pausedAt_ &&
            session.camera().verticalFov() == previousFov_ - 3.f && status.logicalSize == glm::ivec2(930, 570),
            "Viewer did not retain the paused pose while zooming and resizing.");
        noteSize(status);
        Logger::Info("Viewer project replay paused at source seconds=" + std::to_string(pausedAt_) +
            ", camera FOV=" + std::to_string(session.camera().verticalFov()));
        capture_ = "resized";
        activate("Scene");
        break;
    }
    case 25: chooseScene("PBR material spheres"); break;
    case 27: {
        expectProject(session, "pbr");
        const auto* sphere = savedSphere(session.scene());
        require(sphere && !sphere->getMeshes().empty() && hasSavedColor(*sphere->getMeshes().front()) &&
            !session.document().history().canRedo(), "Returning to PBR did not restore the saved project color override.");
        Logger::Info("Viewer project replay returned to saved red=" + std::to_string(viewer_project_replay::savedColor.r));
        capture_ = "returned";
        break;
    }
    }
}

bool ViewerProjectReplay::afterPresent(const ViewerWindowStatus& status, const std::vector<std::uint8_t>* rgb) {
    if (capture_) {
        ++captures_;
        if (rgb) {
            writeViewerWindowSnapshot(output_ / (std::string(capture_) + ".ppm"), status.framebufferSize, *rgb);
            ++written_;
        }
    }
    if (++frame_ != 28) return false;
    require(captures_ == shots.size(), "Viewer project replay did not request all expected window frames.");
    Logger::Info("Viewer project replay captured window frames=" + std::to_string(written_) + "/" +
        std::to_string(captures_) + (written_ == captures_ ? "" : "; window transfer unavailable"));
    return true;
}

}
