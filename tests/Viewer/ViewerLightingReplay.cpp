#include "ViewerLightingReplay.h"
#include "ViewerSession.h"
#include <Editor/EditorUI.h>
#include "ViewerProjectReplay.h"

#include <Editor/WorkbenchText.h>
#include <Application/WorkbenchSelection.h>
#include <Engine/Base/Logger.h>
#include <Engine/Renderer/Renderer.h>
#include <imgui_impl_glfw.h>
#include <imgui_internal.h>
#include <cmath>
#include <fstream>
#include <iterator>
#include <cstdio>
#include <stdexcept>

namespace realtimerenderingengine {
namespace {
void require(bool valid, const char* message) {
    if (!valid) throw std::runtime_error(message);
}
}

ViewerLightingReplay::ViewerLightingReplay(GLFWwindow* window, const std::filesystem::path& output)
    : window_(window), output_(std::filesystem::absolute(output)) {
    std::filesystem::create_directories(output_);
    require(std::filesystem::is_empty(output_), "Use an empty lighting replay directory");
    prepareViewerReplayInput(window_);
    glfwSetWindowSizeLimits(window_, GLFW_DONT_CARE, GLFW_DONT_CARE, 2560, 1440);
}

void ViewerLightingReplay::afterEditorDraw(const ReplayEditorFrame& ui) {
    auto& session = ui.session;
    const auto& frame = ui.frame;
    const auto& selection = ui.editor.selection();
    auto& action = ui.action;
    auto& options = ui.options.froxelFog;
    const auto& actions = ui.input;
    capture_.clear();
    if (frame_ >= 656) return replayDocument(session, action, frame_ - 656);
    if (frame_ >= 630) return replayRecovery(session, selection, action, frame_ - 630);
    if (frame_ >= 477) return replayAssets(session, selection, action, frame_ - 477);
    if (frame_ >= 385) return replayColors(session, selection, frame_ - 385);
    if (frame_ >= 301) return replayTransforms(session, selection, frame_ - 301);
    if (frame_ >= 255) return replaySelection(session, selection, frame_ - 255);
    const auto activate = [](const char* panel, const char* label) {
        auto* window = ImGui::FindWindowByName(panel);
        require(window, "Missing lighting replay panel");
        ImGui::ActivateItemByID(window->GetID(uiText(label)));
    };
    if (frame_ < 4) {
        if (frame_ == 1) activate("Workspace header", "Scene");
        if (frame_ == 2) {
            auto& stack = ImGui::GetCurrentContext()->OpenPopupStack;
            require(!stack.empty() && stack.back().Window, "Scene menu did not open");
            ImGui::ActivateItemByID(stack.back().Window->GetID(uiText("Spotlight shaft")));
        }
        if (frame_ == 3) capture_ = "menu";
        return;
    }
    const auto& roots = session.scene().getRootChildren();
    require(session.sceneEntry().kind == ViewerSceneKind::LightShaft && roots.size() == 5 &&
        roots[0]->getLight() && roots[1]->getFogMedium(), "Missing spotlight or mist");
    auto& lamp = *roots[0];
    auto& mist = *roots[1];
    const auto& fog = frame.froxelFog;
    if (frame_ >= 235) return replayLookRelease(session, actions, frame_ - 235);
    if (frame_ > 186) return replayCapture(session, frame_ - 187);
    if (frame_ > 180) {
        if (frame_ == 183 || frame_ == 186) {
            capture_ = frame_ == 183 ? "large" : "shrunk";
            Logger::Info("Lighting replay " + capture_ + " scene=" + std::to_string(frame.sceneExtent.x) + "x" +
                std::to_string(frame.sceneExtent.y) + ", tile=" + std::to_string(fog.tileSize) + ", grid=" + std::to_string(fog.extent.x) + "x" +
                std::to_string(fog.extent.y) + "x" + std::to_string(fog.extent.z) +
                ", bytes=" + std::to_string(fog.imageBytes) + ", " + froxelFogFallbackText(fog.fallback) +
                ", " + froxelLocalLightingText(fog.localLighting));
            const bool large = frame_ == 183;
            require(frame.sceneFog == SceneFogStatus::Froxel && fog.localShadowProjections == 1 &&
                fog.localLighting == FroxelLocalLightingStatus::ClusteredShadowed &&
                fog.imageBytes <= options.imageBudgetBytes && options.tileSize == 4 && fog.tileSize == (large ? 5u : 4u) &&
                frame.sceneExtent == (large ? glm::ivec2(2000, 1168) : glm::ivec2(788, 482)) &&
                fog.extent == (large ? glm::uvec3(400, 234, 64) : glm::uvec3(197, 121, 64)),
                "Light shaft lost its shadowed fog or tile size after resizing");
        }
        return;
    }
    require(frame.sceneFog == SceneFogStatus::Froxel && fog.temporal == FroxelTemporalStatus::Disabled &&
        frame.sceneExtent == glm::ivec2(788, 482), "Lighting replay requires default spatial froxel rendering");
    // 保持同一机位、灯、介质和曝光。先保留启动帧，再仅改变下一帧采样设置作独立对照。
    if (frame_ <= 6) {
        require(fog.localLighting == FroxelLocalLightingStatus::ClusteredShadowed &&
            fog.localShadowProjections == 1, "Missing volumetric spot shadow");
        Logger::Info(std::string("Lighting replay ") + froxelLocalLightingText(fog.localLighting) +
            ", tile=" + std::to_string(options.tileSize) + ", samples=" +
            std::to_string(options.localLighting.depthSamples) + ", grid=" + std::to_string(fog.extent.x) + "x" + std::to_string(fog.extent.y) + "x" +
            std::to_string(fog.extent.z) + ", bytes=" + std::to_string(fog.imageBytes));
    }
    // 1280×720 默认布局的逻辑坐标。通过回读节点及命令状态检出控件位置或输入时序变化。
    const auto click = [&](unsigned first, float x, float y) {
        if (frame_ == first) moveCursor(x, y);
        if (frame_ == first + 1) pressLeft(true);
        if (frame_ == first + 2) pressLeft(false);
    };
    const auto drag = [&](unsigned first, float x, float y, float delta) {
        if (frame_ == first) moveCursor(x, y);
        if (frame_ == first + 1) pressLeft(true);
        if (frame_ == first + 2) moveCursor(x + delta, y);
        if (frame_ == first + 3) pressLeft(false);
    };
    const auto undo = [&] { activate("Workspace tools", "Undo"); };
    auto& document = session.document();
    const float x = lamp.getTransform().localPosition().x;
    const auto& light = *lamp.getLight();
    const float extinction = mist.getFogMedium()->extinction;
    const auto selected = selection.primary().node;
    click(6, 401, 108);
    // 保持按下时取消，随后再连续拖动一次并松开。
    if (frame_ == 11) moveCursor(1030, 250);
    if (frame_ == 18) moveCursor(1050, 250);
    if (frame_ == 12 || frame_ == 19) pressLeft(true);
    if (frame_ == 13) moveCursor(1110, 250);
    if (frame_ >= 20 && frame_ < 28) moveCursor(1050.f + 8.f * (frame_ - 19), 250);
    // 当帧面板修改下一帧的场景，逐步核对 8 像素 × 每像素 0.02 米，不能只判断终点发生变化。
    if (frame_ >= 21 && frame_ <= 28) {
        const float expected = -2.45f + .16f * float(frame_ - 20);
        require(std::abs(x - expected) < .001f && document.lighting().previewing(), "Lamp drag step mismatch");
    }
    if (frame_ >= 22 && frame_ <= 29) capture_ = "move-" + std::to_string(frame_);
    if (frame_ == 28) pressLeft(false);
    click(31, 900, 160);
    click(37, 86, 196);
    drag(40, 1120, 356, -360);
    drag(48, 1120, 548, -85);
    click(56, 1026, 305);
    click(63, 86, 227);
    drag(67, 1120, 356, -17);
    click(75, 86, 196);
    drag(79, 1120, 356, -240);
    click(84, 86, 227);
    drag(88, 1120, 356, -9);
    switch (frame_) {
    case 4:
        require(options.tileSize == 4 && options.localLighting.depthSamples == 6, "Missing shaft quality preset");
        capture_ = "shaft";
        options.tileSize = 8;
        break;
    case 5:
        capture_ = "tile8-six";
        options.localLighting.depthSamples = 1;
        break;
    case 6:
        capture_ = "tile8-one";
        options.localLighting.depthSamples = 6;
        options.tileSize = 4;
        break;
    case 7: capture_ = "baseline"; break;
    case 10:
        require(selected == lamp.getId(), "Spot icon click missed");
        capture_ = "lamp";
        break;
    case 14:
        require(std::abs(x + .85f) < .001f && document.lighting().previewing(), "Position did not preview");
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_ESCAPE, 0, GLFW_PRESS, 0);
        break;
    case 15:
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_ESCAPE, 0, GLFW_RELEASE, 0);
        pressLeft(false);
        break;
    case 17:
        require(x == -2.45f && !document.hasUnsavedChanges(), "Escape did not restore the lamp");
        capture_ = "cancelled";
        break;
    case 34:
        require(!selected && std::abs(x + 1.17f) < .001f && document.hasUnsavedChanges(), "Lamp drag missed");
        capture_ = "moved";
        break;
    case 35: case 46: case 54: case 61: case 73: undo(); break;
    case 37:
        require(x == -2.45f && !document.hasUnsavedChanges(), "Drag undo did not recover save point");
        capture_ = "undone";
        break;
    case 45:
        require(selected == lamp.getId() && light.intensity == 16.f, "Lamp intensity drag missed");
        capture_ = "dim";
        break;
    case 53:
        require(light.intensity == 34.f && light.outerAngle == 8.5f, "Cone drag missed");
        capture_ = "narrow";
        break;
    case 60:
        require(!light.enabled && light.outerAngle == 17.f && !fog.localShadowProjections, "Light remained on");
        capture_ = "off";
        break;
    case 66:
        require(selected == mist.getId() && light.enabled, "Mist selection failed");
        capture_ = "mist";
        break;
    case 72:
        require(std::abs(extinction - .05f) < .0001f, "Mist drag missed");
        capture_ = "thin";
        break;
    case 75: require(!document.hasUnsavedChanges(), "Lighting undo left unsaved changes"); break;
    case 93:
        generation_ = session.scene().getInstanceId();
        savedIntensity_ = light.intensity;
        savedExtinction_ = extinction;
        require(light.intensity == 22.f && std::abs(extinction - .13f) < .0001f && document.hasUnsavedChanges(), "Missing edits to save");
        action = ProjectAction{ProjectActionKind::Save, generation_, (output_ / "shaft.renderproj").u8string()};
        break;
    case 95:
        require(!document.hasUnsavedChanges(), "Saving lighting edits failed");
        capture_ = "saved";
        action = ProjectAction{ProjectActionKind::Open, generation_, (output_ / "shaft.renderproj").u8string()};
        break;
    case 98:
        require(session.scene().getInstanceId() != generation_ && light.intensity == savedIntensity_ &&
            extinction == savedExtinction_ && !document.hasUnsavedChanges() && !document.history().canUndo(),
            "Reopened document did not recover lamp and mist");
        Logger::Info("Lighting replay restored intensity=" + std::to_string(light.intensity) +
            ", extinction=" + std::to_string(extinction));
        capture_ = "reopened";
        break;
    }
    // 单独平移上方遮挡球，保持灯、介质与相机不动。一般网格变换不写入灯雾项目。
    if (frame_ >= 99 && frame_ <= 118) {
        auto& blocker = *roots[3];
        require(blocker.GetName() == "Shaft occluder", "Missing shaft blocker");
        const float offset = frame_ == 118 ? 0.f : -.1f * float(frame_ - 98);
        blocker.getTransform().setLocalPosition({-.86f + offset, 2.4f, -.18f});
        if (frame_ >= 100) capture_ = "blocker-" + std::to_string(frame_);
    }
    if (frame_ == 120) capture_ = "restored";
    if (frame_ >= 130 && frame_ % 10 == 0) capture_ = "flow-" + std::to_string(frame_);
    // 场景已在绘制面板前渲染。世界矩阵在下一次提取时才更新，记录本次呈现使用的坐标。
    if (wantsPixels()) Logger::Info("Lighting replay " + capture_ +
        " lampX=" + std::to_string(lamp.getTransform().worldMatrix()[3].x) +
        ", blockerX=" + std::to_string(roots[3]->getTransform().worldMatrix()[3].x) +
        ", intensity=" + std::to_string(light.intensity) + ", outer=" + std::to_string(light.outerAngle) +
        ", enabled=" + std::to_string(light.enabled) + ", extinction=" + std::to_string(extinction));
}

namespace {
// 重开、删除都会使旧节点身份失效。只在断言所在帧从当前文档解析预设实例。
SceneNode::Id presetNode(ViewerSession& session) {
    return session.document().modelInstanceNode(session.sceneEntry().presetModelId);
}

ImGuiWindow* inspectorPanel() {
    auto* panel = ImGui::FindWindowByName("Inspector");
    require(panel && panel->Active, "missing inspector panel");
    return panel;
}

// 先定位控件，随后一帧由 ImGui 布局更新导航矩形。点击和拖动仍通过 GLFW 发送。
void locateInspectorItem(const char* label) {
    auto* panel = inspectorPanel();
    ImGui::SetFocusID(panel->GetID(uiText(label)), panel);
}

ImVec2 inspectorItemCenter(const char* label) {
    auto* panel = inspectorPanel();
    const auto& gui = *ImGui::GetCurrentContext();
    require(gui.NavWindow == panel && gui.NavId == panel->GetID(uiText(label)), "inspector focus changed");
    const auto area = ImGui::WindowRectRelToAbs(panel, panel->NavRectRel[ImGuiNavLayer_Main]);
    require(!area.IsInverted() && panel->ClipRect.Contains(area.GetCenter()), "inspector control is not visible");
    return area.GetCenter();
}

void openObjectMenu() {
    auto* panel = ImGui::FindWindowByName("Hierarchy");
    require(panel, "missing hierarchy panel");
    ImGui::ActivateItemByID(panel->GetID(uiText("Objects")));
}

void activateMenuItem(const char* label) {
    auto& stack = ImGui::GetCurrentContext()->OpenPopupStack;
    require(!stack.empty() && stack.back().Window, "missing object menu");
    ImGui::ActivateItemByID(stack.back().Window->GetID(label));
}
}

void ViewerLightingReplay::moveCursor(float x, float y) const {
    ImGui_ImplGlfw_CursorPosCallback(window_, x, y);
}

void ViewerLightingReplay::pressLeft(bool down) const {
    ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, down ? GLFW_PRESS : GLFW_RELEASE, 0);
}

void ViewerLightingReplay::replayAssets(ViewerSession& session, const WorkbenchSelection& selection,
    std::optional<ProjectAction>& action, unsigned step) {
    if (step < 15) return replayMaterialDrop(session, selection, action, step);
    if (step < 17) return; // 等待角色预设完成切场，随后逐帧核对仍在预期场景。
    require(session.sceneEntry().kind == ViewerSceneKind::Character, "asset replay scene not loaded");
    if (step < 40) return replayModelDrop(session, selection, action, step);
    if (step < 60) return replayAnimation(session, step);
    if (step < 89) return replayObjectMenu(session, selection, action, step);
    if (step < 99) return replaySavedObjects(session, selection, action, step);
    if (step < 117) return replayCameras(session, action, step);
    replayEffects(session, action, step);
}

void ViewerLightingReplay::replayMaterialDrop(ViewerSession& session, const WorkbenchSelection& selection,
    std::optional<ProjectAction>& action, unsigned step) {
    auto& scene = session.scene();
    auto& document = session.document();
    auto& history = document.history();
    const auto& roots = scene.getRootChildren();
    const auto destination = [&] { return roots.at(3)->getMeshes().front().get(); };
    switch (step) {
    case 0:
        require(history.undo(scene) && history.undo(scene) && !document.hasUnsavedChanges(), "asset setup failed");
        moveCursor(190, 625);
        break;
    case 1: pressLeft(true); break;
    case 2: pressLeft(false); break;
    case 3:
        require(selection.primary().mesh(scene) == destination(), "asset click did not select mesh slot");
        capture_ = "asset-slot";
        moveCursor(55, 625);
        break;
    case 4: case 9: pressLeft(true); break;
    case 5: moveCursor(555, 225); break;
    case 6: case 12: pressLeft(false); break;
    case 7:
        require(history.canRedo() && !document.hasUnsavedChanges() && roots.size() == 5 &&
            selection.primary().mesh(scene) == destination(), "material instantiated as model");
        capture_ = "asset-wrong-type";
        break;
    case 8: moveCursor(55, 625); break;
    case 10: moveCursor(1100, 146); break;
    case 11: capture_ = "asset-hover"; break;
    case 13: case 14: {
        const auto* target = destination();
        const auto source = roots.at(2)->getMeshes().front()->effectiveMaterialAsset();
        if (step == 13) {
            require(selection.primary().mesh(scene) == target && target->effectiveMaterialAsset() == source &&
                history.canUndo() && !history.canRedo(), "asset drag missed the material slot");
            capture_ = "asset-bound";
            break;
        }
        require(history.undo(scene) && !document.hasUnsavedChanges() && target->effectiveMaterialAsset() != source &&
            history.redo(scene) && target->effectiveMaterialAsset() == source && history.undo(scene),
            "material drop undo/redo failed");
        action = ProjectAction{ProjectActionKind::SelectScene, scene.getInstanceId(), "character"};
        break;
    }
    }
}

void ViewerLightingReplay::replayModelDrop(ViewerSession& session, const WorkbenchSelection& selection,
    std::optional<ProjectAction>& action, unsigned step) {
    auto& scene = session.scene();
    auto& document = session.document();
    auto& history = document.history();
    const auto& roots = scene.getRootChildren();
    switch (step) {
    case 17:
        require(roots.size() == 3 && !document.hasUnsavedChanges(), "missing model");
        capture_ = "asset-character";
        moveCursor(185, 650);
        break;
    case 18: case 24: pressLeft(true); break;
    case 19: case 25: moveCursor(500, 250); break;
    case 20: ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_ESCAPE, 0, GLFW_PRESS, 0); break;
    case 21:
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_ESCAPE, 0, GLFW_RELEASE, 0);
        pressLeft(false);
        break;
    case 23:
        require(roots.size() == 3 && !document.hasUnsavedChanges(), "cancelled drop changed model");
        moveCursor(185, 650);
        break;
    case 26: pressLeft(false); break;
    case 27:
        droppedRoot_ = selection.primary().node;
        require(roots.size() == 4 && roots.back()->getId() == droppedRoot_ && history.canUndo(), "model drop failed");
        capture_ = "asset-added";
        break;
    case 28:
        require(history.undo(scene) && !document.hasUnsavedChanges() && !scene.findNode(droppedRoot_) &&
            history.redo(scene) && scene.findNode(droppedRoot_), "model drop lost stable root");
        generation_ = scene.getInstanceId();
        action = ProjectAction{ProjectActionKind::Save, generation_, (output_ / "model.renderproj").generic_string()};
        break;
    case 30:
        require(!document.hasUnsavedChanges(), "model drop did not save");
        action = ProjectAction{ProjectActionKind::Open, generation_, (output_ / "model.renderproj").generic_string()};
        break;
    case 34:
        require(generation_ != scene.getInstanceId() && roots.size() == 4 && !history.canUndo() &&
            !document.hasUnsavedChanges(), "saved model drop did not reopen");
        capture_ = "asset-reopened";
        Logger::Info("Asset drop restored two model instances, original drop root=" + std::to_string(droppedRoot_));
        break;
    case 35: {
        auto* original = scene.findNode(presetNode(session));
        NodeTransform floor(*roots.front());
        floor.position.x = 7.f;
        require(original && document.transforms().setVisible(*original, false) &&
            document.transforms().previewLocal({roots.front()->getId()}, floor) && document.transforms().finish(true),
            "cannot hide original character or edit floor");
        generation_ = scene.getInstanceId();
        action = ProjectAction{ProjectActionKind::Save, generation_, (output_ / "hidden.renderproj").u8string()};
        break;
    }
    case 37:
        // 材质槽展开时包含路径和动态列表，会把动画控件推到检查器可见区域之外。
        ImGui::ActivateItemByID(inspectorPanel()->GetID(uiText("Material slots")));
        require(!document.hasUnsavedChanges(), "hidden character save failed");
        action = ProjectAction{ProjectActionKind::Open, generation_, (output_ / "hidden.renderproj").u8string()};
        break;
    case 39: {
        auto* original = scene.findNode(presetNode(session));
        require(generation_ != scene.getInstanceId() && !document.hasUnsavedChanges() && original &&
            !original->isVisibleSelf() && roots.size() == 4 && roots.back().get() != original &&
            scene.visibleWorldBounds(*roots.back()).isValid() && roots.front()->getTransform().localPosition().x == 7.f,
            "hidden character, visible sibling or floor lost on reopen");
        require(document.transforms().setVisible(*original, true) && scene.visibleWorldBounds(*original).isValid() &&
            history.undo(scene) && !original->isVisibleSelf() && !document.hasUnsavedChanges(),
            "cannot reveal and undo the restored character");
        Logger::Info("Hidden preset restored, sibling visible, floor x=7, reveal and undo retained save point");
        capture_ = "asset-hidden";
        locateInspectorItem("Blend A to B");
        break;
    }
    }
}

void ViewerLightingReplay::replayAnimation(ViewerSession& session, unsigned step) {
    auto& scene = session.scene();
    auto& document = session.document();
    auto& history = document.history();
    const auto blend = [&] {
        const auto* player = scene.modelPlayback(presetNode(session));
        require(player, "missing character playback");
        return player->state().sample.blend;
    };
    switch (step) {
    // 上一步撤销显隐留下重做分支。取消后继续按住并移动，旧手势不能重新开启。
    case 40: {
        const auto center = inspectorItemCenter("Blend A to B");
        blendCenter_ = {center.x, center.y};
        moveCursor(center.x, center.y);
        break;
    }
    case 41: pressLeft(true); break;
    case 42:
        require(document.playbackPreview().active() && history.canRedo() &&
            blend() > 0.f, "blend drag did not preview");
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_ESCAPE, 0, GLFW_PRESS, 0);
        break;
    case 43:
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_ESCAPE, 0, GLFW_RELEASE, 0);
        moveCursor(blendCenter_.x - 35.f, blendCenter_.y);
        break;
    case 45:
        require(!document.hasUnsavedChanges() && history.canRedo() &&
            blend() == 0.f, "cancelled animation revived on hold");
        pressLeft(false);
        break;
    case 47: moveCursor(blendCenter_.x - 50.f, blendCenter_.y); break;
    case 48: pressLeft(true); break;
    case 49: moveCursor(blendCenter_.x, blendCenter_.y); break;
    case 50: pressLeft(false); break;
    case 52:
        require(!document.previewing() && history.canUndo() && !history.canRedo() &&
            blend() > 0.f && history.undo(scene) &&
            !document.hasUnsavedChanges() && blend() == 0.f,
            "fresh animation drag was not one command");
        Logger::Info("Animation drag: Escape and hold preserved redo, next drag undone once");
        break;
    // 检查器中单步一次。回放时钟已冻结，重开分组文件时必须仍是同一采样。
    case 53: locateInspectorItem("Step 1/30 s"); break;
    case 54: {
        const auto center = inspectorItemCenter("Step 1/30 s");
        moveCursor(center.x, center.y);
        break;
    }
    case 55: pressLeft(true); break;
    case 56: pressLeft(false); break;
    case 58: {
        const auto* playback = scene.modelPlayback(presetNode(session));
        require(playback && playback->state().sample.first && !playback->state().playing &&
            std::abs(playback->state().sample.first->seconds - (.5 + 1. / 30.)) < 1.e-8 &&
            history.undo(scene) && !document.hasUnsavedChanges() && playback->state().sample.first->seconds == .5 &&
            history.redo(scene) && document.hasUnsavedChanges(), "animation step or undo failed");
        capture_ = "animation-step";
        break;
    }
    }
}

void ViewerLightingReplay::replayObjectMenu(ViewerSession& session, const WorkbenchSelection& selection,
    std::optional<ProjectAction>& action, unsigned step) {
    auto& scene = session.scene();
    auto& document = session.document();
    auto& history = document.history();
    const auto& roots = scene.getRootChildren();
    switch (step) {
    case 60: moveCursor(178, 133); break;
    case 61: pressLeft(true); break;
    case 62: pressLeft(false); break;
    case 64:
        capture_ = "object-menu";
        require(selection.primary().node == presetNode(session), "hidden model not selected");
        activateMenuItem(uiText("Duplicate object"));
        break;
    case 66:
        droppedRoot_ = selection.primary().node;
        require(roots.size() == 5 && roots.back()->getId() == droppedRoot_ && droppedRoot_ != presetNode(session) &&
            scene.modelPlayback(droppedRoot_), "object menu did not duplicate the model");
        capture_ = "object-copy";
        openObjectMenu();
        break;
    case 68: activateMenuItem(uiText("Delete object")); break;
    case 70:
        require(roots.size() == 4 && !scene.findNode(droppedRoot_) && !selection.primary().node &&
            history.undo(scene) && scene.findNode(droppedRoot_) && history.redo(scene) && !scene.findNode(droppedRoot_),
            "object deletion or stable undo failed");
        openObjectMenu();
        break;
    case 72: activateMenuItem(uiText("New group")); break;
    case 74:
        require(roots.size() == 5 && roots.back()->getId() == selection.primary().node &&
            roots.back()->getChildren().empty() && !scene.modelPlayback(selection.primary().node), "group not created");
        droppedRoot_ = roots.back()->getId();
        moveCursor(103, 260);
        break;
    case 75: pressLeft(true); break;
    case 76: pressLeft(false); break;
    case 78:
        require(selection.primary().node == presetNode(session), "hierarchy row did not select the original");
        openObjectMenu();
        break;
    case 80: {
        capture_ = "object-targets";
        auto& stack = ImGui::GetCurrentContext()->OpenPopupStack;
        require(!stack.empty() && stack.back().Window, "missing parent targets");
        // 组是最后一个顶层候选。按实际弹窗边界点击，避免通过控件 ID 跳过滚动和遮挡检查。
        const auto* popup = stack.back().Window;
        moveCursor(popup->Pos.x + 42.f, popup->Pos.y + popup->Size.y - 16.f);
        break;
    }
    case 81: pressLeft(true); break;
    case 82: pressLeft(false); break;
    case 84: {
        const auto primary = presetNode(session);
        const auto* original = scene.findNode(primary);
        require(roots.size() == 4 && selection.primary().node == primary && original &&
            original->getParent() == scene.findNode(droppedRoot_) &&
            history.undo(scene) && roots.size() == 5 && history.redo(scene) && roots.size() == 4,
            "reparent selection or redo failed");
        capture_ = "object-grouped";
        generation_ = scene.getInstanceId();
        action = ProjectAction{ProjectActionKind::Save, generation_, (output_ / "objects.renderproj").generic_string()};
        break;
    }
    case 86:
        require(!document.hasUnsavedChanges(), "object save failed");
        action = ProjectAction{ProjectActionKind::Open, generation_, (output_ / "objects.renderproj").generic_string()};
        break;
    }
}

void ViewerLightingReplay::replaySavedObjects(ViewerSession& session, const WorkbenchSelection& selection,
    std::optional<ProjectAction>& action, unsigned step) {
    auto& scene = session.scene();
    auto& document = session.document();
    auto& history = document.history();
    const auto& roots = scene.getRootChildren();
    switch (step) {
    case 89: {
        const auto primary = presetNode(session);
        const auto* original = scene.findNode(primary);
        require(scene.getInstanceId() != generation_ && roots.size() == 4 && primary && original &&
            original->getParent() == roots.back().get() && selection.primary().node == primary &&
            !document.hasUnsavedChanges() && !history.canUndo(), "grouped character did not reopen");
        const auto* playback = scene.modelPlayback(primary);
        require(playback && playback->state().sample.first &&
            std::abs(playback->state().sample.first->seconds - (.5 + 1. / 30.)) < 1.e-8,
            "preset reset the saved clip time");
        auto configured = playback->state();
        configured.rate = 2.;
        configured.looping = false;
        configured.sample.second = configured.sample.first;
        configured.sample.blend = .25f;
        require(scene.setModelPlayback(primary, configured), "tick setup failed");
        RenderFrameOptions fixed;
        session.sampleTick(0, fixed);
        const auto& sampled = scene.modelPlayback(primary)->state();
        require(sampled.rate == 2. && !sampled.looping && sampled.sample.first && sampled.sample.second && sampled.sample.blend == .25f &&
            sampled.sample.first->seconds == configured.sample.first->seconds &&
            document.save(output_ / "tick.renderproj"), "tick replaced playback settings");
        Logger::Info("Animation step restored with group, t=0.533333");
        capture_ = "object-reopened";
        openObjectMenu();
        break;
    }
    case 91: activateMenuItem(uiText("Delete object")); break;
    case 93:
        require(!presetNode(session) && !selection.primary().node && roots.size() == 4 && roots.back()->getChildren().empty(),
            "preset character not removed");
        generation_ = scene.getInstanceId();
        action = ProjectAction{ProjectActionKind::Save, generation_, (output_ / "removed.renderproj").generic_string()};
        break;
    case 95:
        require(!document.hasUnsavedChanges(), "preset removal did not save");
        action = ProjectAction{ProjectActionKind::Open, generation_, (output_ / "removed.renderproj").generic_string()};
        break;
    case 98:
        require(generation_ != scene.getInstanceId() && !presetNode(session) && !selection.primary().node &&
            roots.size() == 4 && !history.canUndo() && !document.hasUnsavedChanges() &&
            scene.modelPlayback(roots.at(2)->getId()), "deleted character returned or sibling lost");
        capture_ = "object-removed";
        Logger::Info("Object menu: copy, delete, undo, group, reparent, reopen and preset removal passed");
        break;
    }
}

void ViewerLightingReplay::replayCameras(ViewerSession& session, std::optional<ProjectAction>& action, unsigned step) {
    auto& scene = session.scene();
    auto& document = session.document();
    auto& history = document.history();
    auto& views = document.cameras();
    const auto cameraMenu = [] {
        auto* tools = ImGui::FindWindowByName("Workspace tools");
        require(tools, "missing camera tools");
        ImGui::ActivateItemByID(tools->GetID(uiText("Cameras")));
    };
    switch (step) {
    case 99:
        require(views.views().size() == 1 && !history.canUndo(), "expected one initial camera");
        session.camera().setPosition({3, 2, 5});
        session.camera().setOrientation(-115.f, -12.f);
        session.camera().setVerticalFov(36.f);
        cameraMenu();
        break;
    case 101: activateMenuItem(uiText("Capture new camera")); break;
    case 103:
        require(views.views().size() == 2 && views.active() == views.views().back().id &&
            document.hasUnsavedChanges(), "camera was not captured");
        cameraMenu();
        break;
    case 105: {
        auto& stack = ImGui::GetCurrentContext()->OpenPopupStack;
        require(!stack.empty() && stack.back().Window, "missing camera menu");
        capture_ = "camera-menu";
        char first[64];
        std::snprintf(first, sizeof(first), uiText("Camera %zu"), std::size_t{1});
        const auto seed = stack.back().Window->GetID(views.views().front().id.c_str());
        ImGui::ActivateItemByID(ImHashStr(first, 0, seed));
        break;
    }
    case 107:
        require(views.active() == views.views().front().id && history.undo(scene) &&
            session.camera().position() == glm::vec3(3, 2, 5) && history.redo(scene) &&
            views.active() == views.views().front().id && history.undo(scene), "camera menu switch or undo failed");
        generation_ = scene.getInstanceId();
        action = ProjectAction{ProjectActionKind::Save, generation_, (output_ / "cameras.renderproj").generic_string()};
        break;
    case 109:
        require(!document.hasUnsavedChanges() && history.canRedo(), "camera save point lost");
        action = ProjectAction{ProjectActionKind::Open, generation_, (output_ / "cameras.renderproj").generic_string()};
        break;
    case 112:
        require(scene.getInstanceId() != generation_ && views.views().size() == 2 &&
            views.active() == views.views().back().id && session.camera().position() == glm::vec3(3, 2, 5) &&
            session.camera().yaw() == -115.f && session.camera().pitch() == -12.f &&
            session.camera().verticalFov() == 36.f && !document.hasUnsavedChanges() && !history.canUndo(),
            "camera view was replaced by the preset");
        capture_ = "camera-reopened";
        Logger::Info("Camera views: 2, active=second, position=(3,2,5), yaw=-115, pitch=-12, fov=36");
        moveCursor(1080, 93);
        break;
    case 113: pressLeft(true); break;
    case 114: pressLeft(false); break;
    }
}

void ViewerLightingReplay::replayEffects(ViewerSession& session, std::optional<ProjectAction>& action, unsigned step) {
    auto& scene = session.scene();
    auto& document = session.document();
    auto& history = document.history();
    const auto* settings = document.effects().current();
    const auto environment = [](const char* key) {
        auto* panel = ImGui::FindWindowByName("Environment");
        require(panel && panel->Active, "environment panel inactive");
        ImGui::ActivateItemByID(panel->GetID(uiText(key)));
    };
    switch (step) {
    case 117:
        require(settings && settings->volumeProfiles.empty(), "unexpected initial volumes");
        capture_ = "effects-before";
        environment("Volumes");
        break;
    case 120: environment("Add volume"); break;
    case 122:
        capture_ = "effects-panel";
        require(settings->volumeProfiles.size() == 1 && history.undo(scene) && !document.hasUnsavedChanges() &&
            settings->volumeProfiles.empty() && history.canRedo(), "add volume history failed");
        moveCursor(1070, 204);
        break;
    case 123: pressLeft(true); break;
    case 124: moveCursor(1190, 204); break;
    case 125:
        require(document.effects().active() && history.canRedo(), "exposure did not start preview");
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_ESCAPE, 0, GLFW_PRESS, 0);
        break;
    case 126:
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_ESCAPE, 0, GLFW_RELEASE, 0);
        moveCursor(1170, 204);
        break;
    case 127: pressLeft(false); break;
    case 129:
        require(history.canRedo() && settings->display.exposure == DisplayOptions{}.exposure &&
            history.redo(scene) && settings->volumeProfiles.size() == 1, "cancelled exposure lost redo");
        moveCursor(1070, 204);
        break;
    case 130: pressLeft(true); break;
    case 131: moveCursor(1120, 204); break;
    case 132: moveCursor(1210, 204); break;
    case 133: pressLeft(false); break;
    case 135:
        require(settings->display.exposure > 3.f && history.undo(scene) &&
            settings->display.exposure == DisplayOptions{}.exposure && history.redo(scene),
            "exposure was not one history command");
        capture_ = "effects-applied";
        generation_ = scene.getInstanceId();
        action = ProjectAction{ProjectActionKind::Save, generation_, (output_ / "effects.renderproj").generic_string()};
        break;
    case 137:
        require(!document.hasUnsavedChanges(), "effects did not save");
        action = ProjectAction{ProjectActionKind::Open, generation_, (output_ / "effects.renderproj").generic_string()};
        break;
    case 140:
        require(generation_ != scene.getInstanceId() && settings && settings->display.exposure > 3.f &&
            settings->volumeProfiles.size() == 1 && !history.canUndo() && !document.hasUnsavedChanges(),
            "effects did not reopen");
        capture_ = "effects-reopened";
        Logger::Info("Effects restored: 1 volume, exposure=" + std::to_string(settings->display.exposure));
        moveCursor(1245, 150);
        break;
    case 141: pressLeft(true); break;
    case 142: pressLeft(false); break;
    case 145: case 147: {
        const auto& stack = ImGui::GetCurrentContext()->OpenPopupStack;
        require(!stack.empty() && stack.back().Window, "color picker did not open");
        const auto origin = stack.back().Window->Pos;
        moveCursor(origin.x + (step == 145 ? 35.f : 90.f), origin.y + 60.f);
        break;
    }
    case 146: pressLeft(true); break;
    case 148:
        require(document.effects().active(), "color picker cancelled its own drag");
        capture_ = "effect-picker";
        pressLeft(false);
        break;
    case 150:
        require(!document.effects().active() && document.hasUnsavedChanges() && history.undo(scene) &&
            !document.hasUnsavedChanges() && history.canRedo(), "color picker did not commit once");
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_ESCAPE, 0, GLFW_PRESS, 0);
        break;
    case 151:
        ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_ESCAPE, 0, GLFW_RELEASE, 0);
        Logger::Info("Effect color picker committed one edit and undo restored the save point");
        break;
    }
}

void ViewerLightingReplay::replayRecovery(ViewerSession& session, const WorkbenchSelection& selection,
    std::optional<ProjectAction>& action, unsigned step) {
    auto& scene = session.scene();
    auto& document = session.document();
    auto& history = document.history();
    const auto source = output_ / "effects.renderproj";
    const auto damaged = output_ / "truncated.renderproj";
    const auto missing = output_ / "unresolved.renderproj";
    const auto read = [](const auto& path) {
        std::ifstream in(path, std::ios::binary);
        require(in.good(), "missing recovery fixture");
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const auto activate = [](const char* window, const char* item) {
        auto* target = ImGui::FindWindowByName(window);
        require(target && target->Active, "missing recovery dialog");
        ImGui::ActivateItemByID(target->GetID(uiText(item)));
    };
    const auto intact = [&] {
        return generation_ == scene.getInstanceId() && selection.primary().node == recoverySelection_ &&
            scene.findNode(recoverySelection_) && history.canUndo() && history.canRedo() && document.hasUnsavedChanges() &&
            document.effects().current()->display.exposure == 2.f && read(source) == originalProject_;
    };
    switch (step) {
    case 0: ImGui_ImplGlfw_CursorPosCallback(window_, 84, 196); break;
    case 1: case 2:
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, step == 1 ? GLFW_PRESS : GLFW_RELEASE, 0);
        break;
    case 4: {
        recoverySelection_ = selection.primary().node;
        generation_ = scene.getInstanceId();
        originalProject_ = read(source);
        auto draft = *document.effects().current();
        draft.display.exposure = 2.f;
        require(document.effects().edit(draft), "cannot prepare recovery edit");
        draft.display.exposure = 3.f;
        require(document.effects().edit(draft) && history.undo(scene) && intact(), "recovery branch not ready");
        std::ofstream(damaged, std::ios::binary) << originalProject_.substr(0, originalProject_.size() - 3);
        auto bytes = originalProject_;
        require(session.sceneEntry().modelPath, "no recovery model in the active preset");
        const std::string uri = session.sceneEntry().modelPath;
        const auto pos = bytes.find(uri);
        require(pos != std::string::npos, "character URI missing");
        bytes.replace(pos, uri.size(), "tests/fixtures/absent-recovery.dae");
        std::ofstream(missing, std::ios::binary) << bytes;
        action = ProjectAction{ProjectActionKind::Open, generation_, damaged.u8string()};
        break;
    }
    case 6: case 12: case 21: activate(uiText("Unsaved project"), "Discard"); break;
    case 9:
        require(intact(), "truncated project damaged live state");
        capture_ = "rejected-truncated";
        action = ProjectAction{ProjectActionKind::Open, generation_, missing.u8string()};
        break;
    case 15:
        require(intact(), "missing model damaged live state");
        activate("Workspace header", "File");
        break;
    case 17: {
        const auto& stack = ImGui::GetCurrentContext()->OpenPopupStack;
        require(!stack.empty() && stack.back().Window, "missing file menu");
        capture_ = "missing-model";
        // 恢复用于重试的项目副本，原始存档始终只读。
        std::ofstream(missing, std::ios::binary) << originalProject_;
        ImGui::ActivateItemByID(stack.back().Window->GetID(uiText("Retry opening project")));
        break;
    }
    case 18:
        require(intact() && action && action->kind == ProjectActionKind::Open && action->value == missing.u8string(),
            "retry did not request the unresolved project");
        break;
    case 24:
        require(generation_ != scene.getInstanceId() && !history.canUndo() && !document.hasUnsavedChanges() &&
            document.effects().current()->display.exposure > 3.f && read(source) == originalProject_,
            "repaired project did not replace the scene atomically");
        Logger::Info("Open recovery: truncated and missing candidates kept selection, undo/redo and old bytes; retry published");
        originalProject_.clear();
        break;
    }
}

void ViewerLightingReplay::replayColors(ViewerSession& session, const WorkbenchSelection& selection, unsigned step) {
    const auto& roots = session.scene().getRootChildren();
    auto& document = session.document();
    auto& io = ImGui::GetIO();
    const auto& history = document.history();
    const auto& a = *roots[3]->getMeshes().front();
    const auto& b = *roots[4]->getMeshes().front();
    const auto mixed = [&] {
        return a.resolvedMaterial().diffuseColor == glm::vec3(.18f, .3f, .42f) &&
            b.resolvedMaterial().diffuseColor == glm::vec3(.85f, .68f, .45f);
    };
    const auto same = [&] {
        const auto value = b.resolvedMaterial().diffuseColor;
        return a.resolvedMaterial().diffuseColor == value && value.r < .85f;
    };
    const auto original = [&] { return mixed() && history.atSavePoint() && history.canRedo() &&
        !history.canUndo() && !document.hasUnsavedChanges(); };
    const auto key = [&](ImGuiKey k, bool down) { io.AddKeyEvent(ImGuiMod_Ctrl, down); io.AddKeyEvent(k, down); };
    const auto x = roots[4]->getTransform().localPosition().x;
    require(selection.items().size() == 2, "material drag changed selection");
    if (step < 30) {
        const auto run = step / 10;
        switch (step % 10) {
        case 0:
            require(original(), "material cancellation lost the original values or redo");
            io.AddMousePosEvent(1025.f + 16.f * run, 260);
            break;
        case 1: io.AddMouseButtonEvent(0, true); break;
        case 2: io.AddMousePosEvent(955, 260); break;
        case 3:
            require(same() && history.canRedo() && document.materialPreview().active(), "missing color preview");
            if (!run) io.AddKeyEvent(ImGuiKey_Escape, true);
            if (run == 1) ImGui_ImplGlfw_WindowFocusCallback(window_, GLFW_FALSE);
            if (run == 2) ImGui::OpenPopup("Color interruption");
            break;
        case 4:
            require(original(), "color cancellation left changes");
            if (!run) io.AddKeyEvent(ImGuiKey_Escape, false);
            if (run == 1) ImGui_ImplGlfw_WindowFocusCallback(window_, GLFW_TRUE);
            if (run == 2 && ImGui::BeginPopup("Color interruption")) {
                ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            io.AddMousePosEvent(1040, 260);
            break;
        case 5: io.AddMousePosEvent(930, 260); break;
        case 6: io.AddMouseButtonEvent(0, false); break;
        case 9: require(original(), "held button restarted color edit"); break;
        }
        return;
    }
    if (step == 30) io.AddMousePosEvent(1070, 260);
    if (step == 31) io.AddMouseButtonEvent(0, true);
    if (step >= 32 && step < 72) io.AddMousePosEvent(1070.f - (step - 31) * 4.f, 260);
    if (step >= 34 && step <= 72)
        require(same() && document.materialPreview().active() && !history.canUndo() && history.canRedo(),
            "continuous color gesture committed early");
    switch (step) {
    case 72: io.AddMouseButtonEvent(0, false); break;
    case 74:
        require(same() && history.canUndo() && !history.canRedo() && !document.previewing(), "color commit failed");
        capture_ = "batch-color";
        io.AddMousePosEvent(764, 436);
        break;
    case 75: io.AddMouseButtonEvent(0, true); break;
    case 76: io.AddMousePosEvent(821, 436); break;
    case 77: io.AddMouseButtonEvent(0, false); break;
    case 79:
        require(x > 1.66f && same() && document.hasUnstoredSceneEdits(), "batch move after color failed");
        capture_ = "batch-moved";
        key(ImGuiKey_Z, true);
        break;
    case 80: case 83: key(ImGuiKey_Z, false); break;
    case 82:
        require(x == 1.66f && same() && !document.hasUnstoredSceneEdits(), "first undo did not isolate movement");
        key(ImGuiKey_Z, true);
        break;
    case 85:
        require(original(), "second undo did not restore colors and save point");
        capture_ = "batch-undone";
        key(ImGuiKey_Y, true);
        break;
    case 86: case 89: key(ImGuiKey_Y, false); break;
    case 88:
        require(x == 1.66f && same(), "first redo did not restore colors");
        key(ImGuiKey_Y, true);
        break;
    case 91:
        require(x > 1.66f && same() && !history.canRedo() && document.hasUnstoredSceneEdits(),
            "second redo did not restore movement");
        capture_ = "batch-redone";
        Logger::Info("Batch color 40 steps, two undo/redo, red=" + std::to_string(b.resolvedMaterial().diffuseColor.r) +
            ", x=" + std::to_string(x));
        break;
    }
}

void ViewerLightingReplay::replayTransforms(ViewerSession& session, const WorkbenchSelection& selection, unsigned step) {
    const auto& roots = session.scene().getRootChildren();
    auto& document = session.document();
    const auto& history = document.history();
    auto& io = ImGui::GetIO();
    const auto position = [&](int i) { return roots[i]->getTransform().localPosition().x; };
    const auto moved = position(4) - 1.66f;
    const auto restored = [&] {
        return position(3) == -.86f && position(4) == 1.66f && !document.hasUnsavedChanges() &&
            !history.canUndo() && history.canRedo() && history.atSavePoint() && !document.previewing();
    };
    const auto tool = [](const char* label) {
        auto* window = ImGui::FindWindowByName("Workspace tools");
        require(window, "missing transform toolbar");
        ImGui::ActivateItemByID(window->GetID(uiText(label)));
    };
    require(selection.items().size() == 2 && selection.primary().node == roots[4]->getId() &&
        selection.contains(roots[3]->getId()), "transform changed selection");
    if (step == 0) io.AddKeyEvent(ImGuiKey_W, true);
    if (step == 1) io.AddKeyEvent(ImGuiKey_W, false);
    if (step == 2) tool("World axes");
    if (step == 3) tool("Snap");
    // 主选球中心在 (724,436)，从红轴按下并跨到检查器松手。每次取消都要保留灯光重做分支。
    if (step >= 5 && step < 35) {
        const auto run = (step - 5) / 10;
        switch ((step - 5) % 10) {
        case 0:
            require(restored(), "transform did not start from the saved state");
            io.AddMousePosEvent(768.f + 10.f * run, 436);
            break;
        case 1: io.AddMouseButtonEvent(0, true); break;
        case 2: io.AddMousePosEvent(1040, 436); break;
        case 3:
            require(moved > 1.f && document.transforms().active() && history.canRedo() && !history.canUndo(),
                "missing model preview or premature history mutation");
            if (run == 0) io.AddKeyEvent(ImGuiKey_Escape, true);
            if (run == 1) ImGui_ImplGlfw_WindowFocusCallback(window_, GLFW_FALSE);
            if (run == 2) ImGui::OpenPopup("Model drag interruption");
            break;
        case 4:
            require(restored(), "interrupted model group was not restored");
            if (run == 0) io.AddKeyEvent(ImGuiKey_Escape, false);
            if (run == 1) ImGui_ImplGlfw_WindowFocusCallback(window_, GLFW_TRUE);
            if (run == 2 && ImGui::BeginPopup("Model drag interruption")) {
                ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            io.AddMousePosEvent(825, 436);
            break;
        case 5: io.AddMousePosEvent(892, 436); break;
        case 6: io.AddMouseButtonEvent(0, false); break;
        case 8: require(restored(), "holding the button restarted the cancelled model drag"); break;
        }
    }
    if (step == 35) io.AddMousePosEvent(759, 436);
    if (step == 36) io.AddMouseButtonEvent(0, true);
    if (step >= 37 && step < 77) io.AddMousePosEvent(759.f + 7.f * (step - 36), 436);
    if (step >= 38 && step <= 77) {
        require(document.transforms().active() && !history.canUndo() && history.canRedo() &&
            std::abs(position(3) + .86f - moved) < .0001f && std::abs(std::round(moved * 4) - moved * 4) < .0001f,
            "unmatched or unsnapped preview");
        if (step == 50) capture_ = "model-group";
    }
    if (step == 77) io.AddMouseButtonEvent(0, false);
    if (step == 79) {
        require(moved > 1.f && document.hasUnstoredSceneEdits() && history.canUndo() && !history.canRedo() &&
            document.save(output_ / "ordinary.renderproj") && !document.hasUnsavedChanges(),
            "ordinary transform did not save");
        Logger::Info("Transform replay 40 steps, 2 objects, snapped dx=" + std::to_string(moved) +
            ", Escape/focus/popup preserved redo, ordinary transform saved");
        io.AddKeyEvent(ImGuiMod_Ctrl, true);
        io.AddKeyEvent(ImGuiKey_Z, true);
    }
    if (step == 80) {
        io.AddKeyEvent(ImGuiKey_Z, false);
        io.AddKeyEvent(ImGuiMod_Ctrl, false);
    }
    if (step == 82) {
        require(document.hasUnsavedChanges() && history.canRedo() && document.save(output_ / "ordinary-undone.renderproj") &&
            restored(), "one undo did not restore the group and preserve redo");
        capture_ = "model-restored";
    }
}

void ViewerLightingReplay::replaySelection(ViewerSession& session, const WorkbenchSelection& selection, unsigned step) {
    const auto& roots = session.scene().getRootChildren();
    const auto lamp = roots[0]->getId(), mist = roots[1]->getId(), blocker = roots[3]->getId(), ball = roots[4]->getId();
    auto& io = ImGui::GetIO();
    const auto activate = [](const char* title, const char* key) {
        auto* panel = ImGui::FindWindowByName(title);
        require(panel, "missing selection replay panel");
        ImGui::ActivateItemByID(panel->GetID(uiText(key)));
    };
    const auto click = [&](unsigned start, int y, ImGuiKey modifier) {
        if (step == start) {
            io.AddKeyEvent(modifier, true);
            io.AddMousePosEvent(84, float(y));
        }
        if (step == start + 1) io.AddMouseButtonEvent(0, true);
        if (step == start + 2) io.AddMouseButtonEvent(0, false);
        if (step == start + 3) io.AddKeyEvent(modifier, false);
    };
    click(5, 228, ImGuiMod_Ctrl);
    click(10, 294, ImGuiMod_Shift);
    // 大框内还包含雾与地板中心。逐一切掉这两个大对象，再检查双球的聚焦构图。
    click(23, 228, ImGuiMod_Ctrl);
    click(27, 260, ImGuiMod_Ctrl);
    switch (step) {
    case 0: activate("Workspace tools", "Reset camera"); break;
    case 2: activate("Workspace tools", "Select (Q)"); break;
    case 3: activate("Inspector", "Lock"); break;
    case 9:
        require(selection.locked().node == lamp && selection.primary().node == mist && selection.contains(lamp) &&
            selection.items().size() == 2, "Ctrl selection or lock failed");
        capture_ = "selection-pin";
        break;
    case 14:
        require(selection.primary().node == blocker && selection.contains(mist) && selection.items().size() == 3,
            "Shift selection missed the range");
        activate("Inspector", "Unlock");
        break;
    case 16: io.AddMousePosEvent(497, 265); break;
    case 17: io.AddMouseButtonEvent(0, true); break;
    case 18: io.AddMousePosEvent(835, 489); break;
    case 20: capture_ = "selection-box"; io.AddMouseButtonEvent(0, false); break;
    case 22:
        require(!selection.locked().node && selection.contains(blocker) && selection.contains(ball), "box missed spheres");
        capture_ = "selection-group";
        require(selection.items().size() == 4 && selection.contains(mist) && selection.contains(roots[2]->getId()),
            "box did not include the fog and floor centers");
        break;
    case 32:
        require(selection.items().size() == 2 && selection.contains(blocker) && selection.contains(ball),
            "Ctrl did not leave the two spheres");
        io.AddKeyEvent(ImGuiKey_F, true);
        break;
    case 33: io.AddKeyEvent(ImGuiKey_F, false); break;
    case 35: {
        const auto bounds = selection.bounds(session.scene());
        const auto clip = session.camera().getView(788.f / 482).viewProjection() * glm::vec4(bounds.center(), 1.f);
        require(clip.w > 0 && glm::length(glm::vec2(clip) / clip.w) < .001f, "F did not center selection");
        require(session.document().history().atSavePoint() && session.document().history().canRedo(),
            "selection changed edit history");
        Logger::Info("Selection replay Ctrl=2 Shift=3 box=4 focused=" + std::to_string(selection.items().size()) +
            " selected=" + std::to_string(selection.primary().node) + ", F centered, saved=1 redo=1");
        capture_ = "selection-focus";
        break;
    }
    case 36: activate("Workspace tools", "Reset camera"); break;
    case 38: io.AddMousePosEvent(448, 205); break;
    case 39: io.AddMouseButtonEvent(0, true); break;
    case 40: io.AddMousePosEvent(1100, 480); break;
    case 41: io.AddKeyEvent(ImGuiKey_Escape, true); break;
    case 42: io.AddKeyEvent(ImGuiKey_Escape, false); break;
    case 43: io.AddMouseButtonEvent(0, false); break;
    case 45:
        require(selection.contains(blocker) && selection.contains(ball), "Escape did not restore the box selection");
        break;
    }
}

void ViewerLightingReplay::replayLookRelease(ViewerSession& session, const WorkbenchActions& actions, unsigned step) {
    // 一轮事件中先按键再松右键。窗口释放回调须结算位移，路由仍记得按键属于飞行。
    const bool escape = step >= 10;
    const auto key = escape ? GLFW_KEY_ESCAPE : GLFW_KEY_W;
    const auto command = escape ? WorkbenchKey::Escape : WorkbenchKey::Translate;
    const auto press = [&](int state) { ImGui_ImplGlfw_KeyCallback(window_, key, 0, state, 0); };
    switch (step % 10) {
    case 0: ImGui_ImplGlfw_CursorPosCallback(window_, 700, 350); break;
    case 1: ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_RIGHT, GLFW_PRESS, 0); break;
    case 2:
        require(session.flyCamera().isLooking(), "right button failed to capture");
        press(GLFW_PRESS);
        ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_RIGHT, GLFW_RELEASE, 0);
        require(!session.flyCamera().isLooking(), "release callback missed the camera");
        break;
    case 3:
        require(!actions.input.rightDown && actions.input.key == command, "release and key did not share one frame");
        require(actions.command == WorkbenchKey::None, "release leaked a flight key into the workbench");
        press(GLFW_RELEASE);
        break;
    case 4:
        // 为独立的 Esc 建立最大化层，避免关闭回放窗口。
        if (escape) ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_M, 0, GLFW_PRESS, 0);
        break;
    case 5:
        if (escape) ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_M, 0, GLFW_RELEASE, 0);
        break;
    case 7: press(GLFW_PRESS); break;
    case 8:
        require(actions.input.key == command && actions.command == command, "independent key was swallowed after release");
        press(GLFW_RELEASE);
        Logger::Info(std::string("Flight release isolated ") + (escape ? "Escape" : "W") + ", independent key accepted");
        break;
    }
}

void ViewerLightingReplay::replayCapture(ViewerSession& session, unsigned step) {
    auto& document = session.document();
    const auto& history = document.history();
    const auto& lamp = *session.scene().getRootChildren().front();
    const float x = lamp.getTransform().localPosition().x;
    const auto move = [&](int px, int py) { ImGui_ImplGlfw_CursorPosCallback(window_, px, py); };
    const auto button = [&](int state) { ImGui_ImplGlfw_MouseButtonCallback(window_, GLFW_MOUSE_BUTTON_LEFT, state, 0); };
    const auto historyKey = [](ImGuiKey key, bool pressed) {
        auto& io = ImGui::GetIO();
        io.AddKeyEvent(ImGuiMod_Ctrl, pressed);
        io.AddKeyEvent(key, pressed);
    };
    // 层级选灯，在检查器按下，跨到图像内松开。一次撤销返回刚重开的保存点。
    if (step == 0) move(88, 196);
    if (step == 1) button(GLFW_PRESS);
    if (step == 2) button(GLFW_RELEASE);
    if (step == 4) move(1050, 250);
    if (step == 5) button(GLFW_PRESS);
    if (step == 6) move(980, 250);
    if (step == 7) move(950, 250);
    if (step == 8) button(GLFW_RELEASE);
    if (step == 10) {
        require(std::abs(x + 4.45f) < .001f && history.canUndo() && !history.canRedo() &&
            !document.lighting().previewing(), "cross-panel release did not commit");
        capture_ = "cross-panel";
        historyKey(ImGuiKey_Z, true);
    }
    if (step == 11) historyKey(ImGuiKey_Z, false);
    if (step >= 13 && step < 43) {
        // 同一重做分支上依次尝试 Esc、平台失焦和弹窗。回到窗口不能恢复已取消的预览。
        const auto run = (step - 13) / 10;
        const auto phase = (step - 13) % 10;
        if (phase == 0 || phase == 8) {
            require(x == -2.45f && !history.canUndo() && history.canRedo() && history.atSavePoint() &&
                !document.hasUnsavedChanges(), "interrupted drag changed history or left a dirty lamp");
            if (phase == 0) move(1028 + 13 * run, 250);
            else Logger::Info(std::string("Input replay restored lamp after ") +
                (run == 0 ? "Escape" : run == 1 ? "focus loss" : "popup") +
                ", x=" + std::to_string(x) + ", undo=0, redo=1, saved=1");
        }
        if (phase == 1) button(GLFW_PRESS);
        if (phase == 2) move(930, 250);
        if (phase == 3) {
            require(x < -3.f && document.lighting().previewing(), "missing cross-panel preview");
            if (run == 0) ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_ESCAPE, 0, GLFW_PRESS, 0);
            if (run == 1) ImGui_ImplGlfw_WindowFocusCallback(window_, GLFW_FALSE);
            if (run == 2) ImGui::OpenPopup("Capture interruption");
        }
        if (phase == 4) {
            require(x == -2.45f && !document.lighting().previewing(), "capture did not cancel immediately");
            if (run == 0) ImGui_ImplGlfw_KeyCallback(window_, GLFW_KEY_ESCAPE, 0, GLFW_RELEASE, 0);
            if (run == 1) ImGui_ImplGlfw_WindowFocusCallback(window_, GLFW_TRUE);
            if (run == 2 && ImGui::BeginPopup("Capture interruption")) {
                ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            move(1040, 250);
        }
        if (phase == 5) move(900, 250);
        if (phase == 6) button(GLFW_RELEASE);
    }
    if (step == 43) historyKey(ImGuiKey_Y, true);
    if (step == 44) historyKey(ImGuiKey_Y, false);
    if (step == 45) {
        require(std::abs(x + 4.45f) < .001f && history.canUndo() && !history.canRedo(), "redo branch lost");
        historyKey(ImGuiKey_Z, true);
    }
    if (step == 46) historyKey(ImGuiKey_Z, false);
    if (step == 47) {
        require(!document.hasUnsavedChanges() && history.canRedo(), "second undo failed");
        capture_ = "cross-restored";
    }
}

bool ViewerLightingReplay::afterPresent(const ReplayPresentation& sample) {
    require(sample.displayed, "Replay did not present its scene.");
    const auto& status = sample.window;
    const double seconds = glfwGetTime() - sample.frameStart;
    if (wantsPixels()) {
        require(sample.pixels != nullptr, "Lighting replay did not capture its frame.");
        writeViewerWindowSnapshot(output_ / (capture_ + ".ppm"), status.framebufferSize, *sample.pixels);
    }
    if (frame_ == 180) glfwSetWindowSize(window_, 2560, 1440);
    if (frame_ == 183) glfwSetWindowSize(window_, 1280, 720);
    if (!wantsPixels() && frame_ > 120 && frame_ <= 180) {
        frameSeconds_ += seconds;
        ++timedFrames_;
    }
    const bool complete = ++frame_ == 688;
    if (complete) Logger::Info("Lighting replay finished, wall ms/frame excluding readback=" +
        std::to_string(1000. * frameSeconds_ / timedFrames_) + ", frames=" + std::to_string(timedFrames_));
    return complete;
}

}
