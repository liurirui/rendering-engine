#include <Editor/WorkbenchText.h>
#include "ViewerProjectReplay.h"
#include "ViewerSession.h"
#include <Editor/EditorUI.h>
#include "ViewerWindowPresentation.h"

#include <Application/Workspace.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Logger.h>
#include <Engine/Renderer/Renderer.h>
#include <imgui_impl_glfw.h>
#include <imgui_internal.h>
#include <algorithm>
#include <array>
#include <stdexcept>

namespace realtimerenderingengine {
namespace {
constexpr char editor[] = "Inspector";
constexpr float editedRed = .125f;
constexpr std::array shots{"selected", "edited", "cancel-close", "undone", "fog",
    "motion", "character", "playing", "resized", "returned", "environment", "rendering", "graph",
    "narrow-panel", "narrow-restored", "maximized", "debug", "presentation", "layout-menu", "edit-restored", "split", "docked", "reordered", "hidden", "recovered"};

void require(bool success, const char* failure) {
    if (!success) throw std::runtime_error(failure);
}

ImGuiWindow& panel(const char* name = editor) {
    auto* window = ImGui::FindWindowByName(name);
    if (!window) throw std::runtime_error("Viewer project replay cannot find its Editor panel.");
    return *window;
}

void verifyColorPreviews(std::string_view shot, glm::ivec2 size, const std::vector<std::uint8_t>& rgb) {
    if (shot != "selected" && shot != "edited" && shot != "undone") return;
    // 线性 (0.875 或 0.125, 0.375, 0.1875) 按标准 sRGB 分段曲线编码到 8 位。
    // 分别在检查器和资产区找色块内部，不依赖具体字宽、滚动条或场景光照。
    const std::array<int, 3> expected{shot == "edited" ? 99 : 240, 165, 120};
    const auto count = [&](int x0, int y0, int x1, int y1) {
        std::size_t matches = 0;
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                const auto pixel = (std::size_t(y) * size.x + x) * 3;
                bool close = true;
                for (int i = 0; i < 3; ++i) close &= std::abs(int(rgb.at(pixel + i)) - expected[i]) <= 1;
                if (close) ++matches;
            }
        }
        return matches;
    };
    const auto inspector = count(size.x * 1000 / 1280, size.y * 110 / 720, size.x, size.y * 558 / 720);
    const auto assets = count(0, size.y * 597 / 720, size.x, size.y * 694 / 720);
    Logger::Info("Viewer sRGB preview " + std::string(shot) + " expected red=" + std::to_string(expected[0]) +
        ", inspector pixels=" + std::to_string(inspector) + ", asset pixels=" + std::to_string(assets));
    require(inspector >= 16 * 16 && assets >= 16 * 16, "Material preview colors differ from the sRGB reference.");
}

void activate(const char* text) {
    const std::string_view id(text);
    const auto* name = id == "Scene" ? "Workspace header" : id == "Undo" ? "Workspace tools" : editor;
    ImGui::ActivateItemByID(panel(name).GetID(uiText(text)));
}

void chooseScene(const char* label) {
    auto& stack = ImGui::GetCurrentContext()->OpenPopupStack;
    require(!stack.empty() && stack.back().Window, "Viewer scene picker did not open.");
    ImGui::ActivateItemByID(stack.back().Window->GetID(uiText(label)));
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
    return mesh.materialInstance() && mesh.materialInstance()->overrides.find("baseColor") &&
        mesh.resolvedMaterial().diffuseColor == viewer_project_replay::savedColor;
}
}

void prepareViewerReplayInput(GLFWwindow* window) {
    ImGui::GetIO().IniFilename = nullptr;
    // 仅回放进程接管指针位置。窗口缩放可能触发系统位置通知，不能覆盖回放刚注入的逻辑坐标。
    glfwSetCursorPosCallback(window, nullptr);
    glfwSetCursorEnterCallback(window, nullptr);
    ImGui_ImplGlfw_CursorEnterCallback(window, GLFW_TRUE);
}

ViewerProjectReplay::ViewerProjectReplay(GLFWwindow* window, const std::filesystem::path& output, bool dpiReplay)
    : dpiReplay_(dpiReplay), window_(window), output_(output) {
    prepareViewerReplayInput(window_);
    std::filesystem::create_directories(output_);
    if (dpiReplay_) {
        // 只对尺寸回放放宽系统默认的桌面边界，仍使用真实窗口和原交换链读回。
        glfwSetWindowSizeLimits(window_, GLFW_DONT_CARE, GLFW_DONT_CARE, 3840, 2160);
        return;
    }
    for (const auto* name : shots) std::filesystem::remove(output_ / (std::string(name) + ".ppm"));
}

std::uint32_t ViewerProjectReplay::redControl() const {
    const int scope = static_cast<int>(MaterialScope::Instance);
    auto id = ImHashData(&scope, sizeof(scope), panel().GetID(sphere_));
    id = ImHashStr("baseColor", 0, id);
    id = ImHashStr(uiText("Base Color"), 0, id);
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

void ViewerProjectReplay::beforeImports(ViewerSession& session) {
    if (dpiReplay_ || frame_ != 30) return;
    // 模拟本轮设备上传完成。新球位于相机到原球心的射线上，遮挡上次看到的球。
    const auto* sphere = savedSphere(session.scene());
    require(sphere && !sphere->getMeshes().empty(), "Missing occlusion target.");
    const auto& source = *sphere->getMeshes().front();
    require(bool(source.geometryAsset()), "Missing occlusion geometry.");
    ModelAsset model;
    model.sourcePath = "viewport-occluder.obj";
    model.meshes.push_back(std::make_shared<MeshAsset>(*source.geometryAsset()));
    model.meshes.front()->material = std::make_shared<MaterialAsset>();
    model.root = std::make_shared<ModelNodeAsset>();
    model.root->name = "New foreground model";
    model.root->meshIndices.push_back(0);
    auto& transform = model.root->localTransform;
    transform = sphere->getTransform().worldMatrix();
    transform[3] = glm::mix(transform[3], glm::vec4(session.camera().position(), 1.f), .25f);
    require(session.document().attachModel(model), "Cannot attach foreground model.");
    attachedNode_ = session.scene().getRootChildren().back()->getId();
}

void ViewerProjectReplay::afterEditorDraw(const ReplayEditorFrame& ui) {
    auto& session = ui.session;
    const auto& rendered = ui.frame;
    const auto& status = ui.window;
    const auto& workspace = ui.workspace;
    const auto scale = ui.options.renderScale;
    const auto selected = ui.editor.selectedNodeId();
    const auto face = ui.editor.selectedFace();
    capture_ = nullptr;
    if (dpiReplay_) {
        replayDpi(session, rendered, status, selected, face, workspace);
        return;
    }
    const auto moveToPivot = [&](float offset = 0.f) {
        const auto* object = session.scene().findNode(attachedNode_);
        require(object && selected == attachedNode_, "Temporary panel changed selection.");
        const auto clip = rendered.view.viewProjection() * object->getTransform().worldMatrix()[3];
        const auto size = status.logicalSize;
        ImGui_ImplGlfw_CursorPosCallback(window_, (.5f + .5f * clip.x / clip.w) * size.x + offset,
            76.f + (.5f - .5f * clip.y / clip.w) * (size.y - 102.f));
    };
    if (frame_ >= 71) {
        const auto* leave = ImGui::FindWindowByName(uiText("Unsaved project"));
        require(!glfwWindowShouldClose(window_) && (!leave || !leave->Active) && selected == attachedNode_ &&
            generation_ == session.scene().getInstanceId(), "Workspace shortcut requested departure or lost selection.");
    }
    if (frame_ >= 90) {
        auto& history = session.document().history();
        require(!history.canUndo() && history.canRedo() && history.atSavePoint() &&
            !session.document().hasUnstoredSceneEdits(), "A workspace drag changed transform history.");
        replayDock(frame_ - 90, workspace, rendered);
        if (dockComplete_) {
            const auto& transform = session.scene().findNode(attachedNode_)->getTransform();
            require(history.redo(session.scene()) && transform.localScale().x > 1.f &&
                transform.localScale().x < scaleBeforeDrag_ && history.redo(session.scene()) &&
                transform.localScale().x == scaleBeforeDrag_ && !history.canRedo() &&
                session.document().hasUnstoredSceneEdits(), "Dock actions lost the two scale commands");
            Logger::Info("Dock preserved both scale commands, redone x=" + std::to_string(scaleBeforeDrag_));
        }
        return;
    }
    const auto escape = [&](int action) { ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_ESCAPE, 0, action, 0); };
    switch (frame_) {
    case 0:
        expectProject(session, "pbr");
        noteSize(status);
        require(status.presentationFps == 0. && ImGui::GetFont()->FindGlyphNoFallback(0x2212),
            "Unexpected first-frame cadence or missing minus sign.");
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
        // 用固定首屏规格独立求点，防止宿主和回放一起错误使用全窗。
        require(status.logicalSize == glm::ivec2(1280, 720), "Unexpected Viewer replay window size.");
        const ImVec2 point(212.f + (.5f + .5f * clip.x / clip.w) * 788.f,
            76.f + (.5f - .5f * clip.y / clip.w) * 482.f);
        require(clip.w > 0.f && point.x >= 212.f && point.x < 1000.f && point.y >= 76.f && point.y < 558.f &&
            point.x < panel().Rect().Min.x && rendered.displayExtent == glm::ivec2(788, 482),
            "Viewer material replay target is outside the free viewport.");
        require(std::abs(rendered.view.projection[1][1] / rendered.view.projection[0][0] - 788.f / 482.f) < 1.e-5f,
            "Viewer camera aspect does not follow the displayed image.");
        if (rendered.requestedUpscaler == UpscalerMode::Taau && scale == .67f)
            require(rendered.appliedUpscaler == UpscalerMode::Taau && rendered.sceneExtent == glm::ivec2(528, 323),
                "The 0.67 viewport replay did not reconstruct from the expected scene pixels.");
        Logger::Info("Viewer project replay display=788x482, scene=" + std::to_string(rendered.sceneExtent.x) + "x" +
            std::to_string(rendered.sceneExtent.y) + ", upscaler=" + upscalerModeText(rendered.appliedUpscaler));
        Logger::Info("Viewer project replay viewport click=" + std::to_string(point.x) + "," + std::to_string(point.y));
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
        auto* popup = ImGui::FindWindowByName(uiText("Unsaved project"));
        require(popup && popup->Active, "Closing a dirty Viewer with a collapsed Editor did not show confirmation.");
        capture_ = "cancel-close";
        ImGui::ActivateItemByID(popup->GetID(uiText("Cancel")));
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
        Logger::Info(std::string("Viewer project replay fog=") + sceneFogStatusText(rendered.sceneFog)
            + ", scene=" + std::to_string(rendered.sceneExtent.x) + "x" + std::to_string(rendered.sceneExtent.y)
            + ", grid=" + std::to_string(rendered.froxelFog.extent.x) + "x" + std::to_string(rendered.froxelFog.extent.y)
            + "x" + std::to_string(rendered.froxelFog.extent.z) + ", bytes=" + std::to_string(rendered.froxelFog.imageBytes)
            + ", " + froxelTemporalStatusText(rendered.froxelFog.temporal) + ", " + upscalerModeText(rendered.appliedUpscaler));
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
        ImGui_ImplGlfw_CursorPosCallback(window_, 465, 280);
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
    case 24:
        // 本次滚轮与尺寸变化同批到达，没有与新矩形匹配的成功帧，不能让镜头跳动。
        require(status.logicalSize == glm::ivec2(930, 570) && rendered.displayExtent == glm::ivec2(930, 468) &&
            session.camera().verticalFov() == previousFov_, "A stale viewport consumed the zoom.");
        ImGui_ImplGlfw_ScrollCallback(window_, 0., 3.);
        break;
    case 25: {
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
    case 26: {
        // 播放和暂停已是两个文档命令。计时与滚轮不入历史，撤销两次才应恢复可直接切换的保存点。
        auto& document = session.document();
        auto& history = document.history();
        require(document.hasUnsavedChanges() && history.undo(session.scene()) && characterState(session).playing &&
            document.hasUnsavedChanges() && history.undo(session.scene()) && !document.hasUnsavedChanges() &&
            !history.canUndo() && history.canRedo() && !characterState(session).playing &&
            characterState(session).sample.first && characterState(session).sample.first->seconds == .5,
            "Viewer playback history did not return to the original character pose");
        Logger::Info("Viewer project replay undid Pause and Play before leaving the character.");
        chooseScene("PBR material spheres");
        break;
    }
    case 28: {
        expectProject(session, "pbr");
        const auto* sphere = savedSphere(session.scene());
        require(sphere && !sphere->getMeshes().empty() && hasSavedColor(*sphere->getMeshes().front()) &&
            !session.document().history().canRedo(), "Returning to PBR did not restore the saved project color override.");
        Logger::Info("Viewer project replay returned to saved red=" + std::to_string(viewer_project_replay::savedColor.r));
        capture_ = "returned";
        const auto clip = rendered.view.viewProjection() * sphere->getTransform().worldMatrix()[3];
        ImGui_ImplGlfw_CursorPosCallback(window_, (.5f + .5f * clip.x / clip.w) * 930.f,
            76.f + (.5f - .5f * clip.y / clip.w) * 468.f);
        break;
    }
    case 29:
        originalSelection_ = selected;
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
        break;
    case 30:
        require(attachedNode_ && selected == originalSelection_, "Unpresented geometry consumed a stale click.");
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
        break;
    case 31:
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
        break;
    case 32:
        require(selected == attachedNode_, "The newly presented foreground model was not selectable.");
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
        Logger::Info("Viewer project replay rejected stale selection and picked the presented foreground model.");
        glfwSetWindowSize(window_, 1280, 720);
        break;
    case 33:
        ImGui::ActivateItemByID(panel("Right tabs").GetID("###Environment"));
        break;
    case 35:
        require(panel("Environment").Active && !panel(editor).Active, "Environment did not replace the inspector.");
        capture_ = "environment";
        ImGui::ActivateItemByID(panel("Right tabs").GetID("###Rendering"));
        break;
    case 37:
        require(panel("Rendering").Active, "Missing rendering settings.");
        capture_ = "rendering";
        ImGui::ActivateItemByID(panel("Right tabs").GetID("###Inspector"));
        break;
    case 39:
        require(panel(editor).Active && selected == attachedNode_, "Changing tabs lost the selection.");
        ImGui::ActivateItemByID(panel("Bottom tabs").GetID("###Imports"));
        break;
    case 41:
        require(panel("Imports").Active, "Missing import queue.");
        ImGui::ActivateItemByID(panel("Bottom tabs").GetID("###Console"));
        break;
    case 43:
        require(panel("Console").Active, "Missing console.");
        ImGui::ActivateItemByID(panel("Workspace status").GetID(uiText("Profiler")));
        break;
    case 45:
        require(panel("Profiler").Active, "Status bar did not open the profiler.");
        Logger::Info("Viewer status opened the profiler. FPS=" + std::to_string(status.presentationFps));
        ImGui::ActivateItemByID(panel("Bottom tabs").GetID("###Graph"));
        break;
    case 47:
        require(panel("Graph").Active && selected == attachedNode_, "Missing graph or changed selection.");
        capture_ = "graph";
        break;
    case 48:
        ImGui::ActivateItemByID(panel("Workspace tools").GetID(uiText("Scale (R)")));
        break;
    case 49:
        ImGui::ActivateItemByID(panel("Workspace tools").GetID(uiText("Panels")));
        break;
    case 51: {
        require(status.logicalSize == glm::ivec2(920, 640) && panel(editor).Active, "Missing narrow panel.");
        bool clipped = false;
        for (const auto& command : ImGui::GetForegroundDrawList()->CmdBuffer) {
            if (command.ElemCount && command.ClipRect.x == 320.f && command.ClipRect.y == 76.f &&
                command.ClipRect.z == 920.f && command.ClipRect.w == 614.f) clipped = true;
        }
        require(clipped, "Gizmo was hidden or not clipped against the narrow panel.");
        capture_ = "narrow-panel";
        ImGui_ImplGlfw_CursorPosCallback(window_, 295, 117);
        break;
    }
    case 52:
        require(ImGui::GetIO().WantCaptureMouse, "The panel did not capture the covered area.");
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
        break;
    case 53:
        require(selected == attachedNode_, "A click passed through the temporary panel.");
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
        break;
    case 54: case 59:
        scaleBeforeDrag_ = session.scene().findNode(attachedNode_)->getTransform().localScale().x;
        moveToPivot();
        break;
    case 55: case 60:
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
        break;
    case 56: case 61:
        moveToPivot(16.f);
        break;
    case 57: case 62:
        require(selected == attachedNode_ &&
            session.scene().findNode(attachedNode_)->getTransform().localScale().x > scaleBeforeDrag_,
            "The exposed scale handle did not respond.");
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
        break;
    case 58:
        ImGui::ActivateItemByID(panel("Right tabs").GetID(uiText("Close")));
        break;
    case 63:
        require(!panel(editor).Active, "The temporary panel did not close.");
        capture_ = "narrow-restored";
        Logger::Info("Viewer project replay clipped the Gizmo, blocked the covered click and scaled twice.");
        break;
    case 64:
        require(panel("Graph").Active && panel(editor).Active, "Window resize lost tabs.");
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_M, 0, GLFW_PRESS, 0);
        break;
    case 65:
        require(rendered.displayExtent == glm::ivec2(1280, 618) && !panel(editor).Active, "Maximize failed.");
        capture_ = "maximized";
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_M, 0, GLFW_RELEASE, 0);
        break;
    case 66:
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_M, 0, GLFW_PRESS, 0);
        break;
    case 67:
        require(rendered.displayExtent == glm::ivec2(788, 482) && selected == attachedNode_ &&
            panel("Graph").Active && panel(editor).Active, "Restoring the viewport lost selection or tabs.");
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_M, 0, GLFW_RELEASE, 0);
        ImGui::ActivateItemByID(panel("Workspace header").GetID(uiText("Debug")));
        break;
    case 69:
        require(panel("Graph").Active && panel("Rendering").Active, "Debug mode did not open diagnostics.");
        capture_ = "debug";
        ImGui::ActivateItemByID(panel("Workspace header").GetID(uiText("Present")));
        break;
    case 71:
        require(rendered.displayExtent == glm::ivec2(1280, 618) && !panel("Graph").Active &&
            !panel("Rendering").Active && session.scene().getInstanceId() == generation_, "Presentation reloaded the scene.");
        capture_ = "presentation";
        require(ImGui::GetForegroundDrawList()->VtxBuffer.empty(), "Presentation retained the active scale tool.");
        scaleBeforeDrag_ = session.scene().findNode(attachedNode_)->getTransform().localScale().x;
        moveToPivot();
        break;
    case 72:
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
        break;
    case 73:
        moveToPivot(16.f);
        break;
    case 74:
        require(session.scene().findNode(attachedNode_)->getTransform().localScale().x == scaleBeforeDrag_,
            "A hidden scale handle edited the presentation.");
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
        break;
    case 75:
        // ImGui 会把松开鼠标后同批到达的键盘事件延至下一帧，分帧核实每一层的状态。
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_M, 0, GLFW_PRESS, 0);
        break;
    case 76:
        require(workspace.maximized, "Presentation did not enter maximized mode.");
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_M, 0, GLFW_RELEASE, 0);
        ImGui::ActivateItemByID(panel("Workspace header").GetID(uiText("Layout")));
        break;
    case 78:
        require(ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup), "Layout menu was not open.");
        capture_ = "layout-menu";
        escape(GLFW_PRESS);
        break;
    case 79:
        require(!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup) && workspace.maximized &&
            workspace.mode() == WorkspaceMode::Presentation, "Escape dismissed workspace layers behind the menu.");
        escape(GLFW_RELEASE);
        break;
    case 80: escape(GLFW_PRESS); break;
    case 81:
        require(!workspace.maximized && workspace.mode() == WorkspaceMode::Presentation &&
            !panel("Graph").Active && !panel("Rendering").Active, "Escape did not dismiss exactly one layer.");
        escape(GLFW_RELEASE);
        break;
    case 82: escape(GLFW_PRESS); break;
    case 83:
        require(workspace.mode() == WorkspaceMode::Debug && panel("Graph").Active && panel("Rendering").Active,
            "Escape did not restore debug mode.");
        escape(GLFW_RELEASE);
        ImGui::ActivateItemByID(panel("Workspace header").GetID(uiText("Edit")));
        break;
    case 85:
        require(panel(editor).Active, "Edit mode did not restore its inspector.");
        ImGui::ActivateItemByID(panel("Workspace header").GetID(uiText("Present")));
        break;
    case 87:
        require(!panel(editor).Active, "Presentation did not hide the inspector.");
        escape(GLFW_PRESS);
        break;
    case 88:
        escape(GLFW_RELEASE);
        require(workspace.mode() == WorkspaceMode::Edit && panel("Graph").Active && panel(editor).Active &&
            !ImGui::GetForegroundDrawList()->VtxBuffer.empty(), "Escape did not restore editing overlays.");
        break;
    case 89: {
        // 两次真实缩放均记录命令。撤销回初始比例，再确认后续停靠操作不写入或截断重做分支。
        auto& history = session.document().history();
        const auto& transform = session.scene().findNode(attachedNode_)->getTransform();
        require(!history.canRedo() && session.document().hasUnstoredSceneEdits() &&
            history.undo(session.scene()) && transform.localScale().x < scaleBeforeDrag_ &&
            transform.localScale().x > 1.f && history.undo(session.scene()) &&
            transform.localScale() == glm::vec3(1.f) && history.atSavePoint() && !history.canUndo() &&
            !session.document().hasUnstoredSceneEdits(), "Two scales did not undo to the original model");
        capture_ = "edit-restored";
        Logger::Info("Viewer project replay restored the selection and tabs after M and mode switches.");
        break;
    }
    }
}

bool ViewerProjectReplay::afterPresent(const ReplayPresentation& sample) {
    require(sample.displayed, "Replay did not present its scene.");
    const auto& status = sample.window;
    const auto* rgb = sample.pixels;
    if (capture_) {
        ++captures_;
        if (rgb) {
            writeViewerWindowSnapshot(output_ / (std::string(capture_) + ".ppm"), status.framebufferSize, *rgb);
            verifyColorPreviews(capture_, status.framebufferSize, *rgb);
            ++written_;
        }
    }
    if (dpiReplay_) return advanceDpiReplay();
    // 图表帧还要读回原交换链。完成呈现和读回后才能调整下一帧窗口。
    if (frame_ == 47) glfwSetWindowSize(window_, 920, 640);
    if (frame_ == 63) glfwSetWindowSize(window_, 1280, 720);
    ++frame_;
    if (!dockComplete_) return false;
    require(captures_ == shots.size(), "Viewer project replay did not request all expected window frames.");
    Logger::Info("Viewer project replay captured window frames=" + std::to_string(written_) + "/" +
        std::to_string(captures_) + (written_ == captures_ ? "" : "; window transfer unavailable"));
    return true;
}

}
