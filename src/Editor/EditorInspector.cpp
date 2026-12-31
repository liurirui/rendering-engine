#include "EditorPanels.h"
#include "InspectorLayout.h"
#include "LightingInspector.h"
#include "WorkbenchText.h"

#include <Application/ProjectAnimation.h>
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>

namespace realtimerenderingengine {
namespace {
std::string animationItemLabel(const std::string& name, const char* prefix, std::size_t index) {
    return name.empty() ? prefix + std::to_string(index + 1) : name;
}

bool chooseAnimationClip(const char* label, const ModelAsset& asset, std::optional<ModelClipSample>& clip, float weight) {
    const auto current = clip ? animationItemLabel(asset.animations[clip->clip].name, uiText("Clip "), clip->clip) : uiText("Rest Pose");
    const auto preview = current + " (" + std::to_string(std::lround(weight * 100.f)) + "%)";
    if (!ImGui::BeginCombo(label, preview.c_str())) return false;
    bool changed = false;
    if (ImGui::Selectable(uiText("Rest Pose"), !clip) && clip) {
        clip.reset();
        changed = true;
    }
    for (std::size_t index = 0; index < asset.animations.size(); ++index) {
        ImGui::PushID(static_cast<int>(index));
        const auto name = animationItemLabel(asset.animations[index].name, uiText("Clip "), index);
        const bool selected = clip && clip->clip == index;
        if (ImGui::Selectable(name.c_str(), selected) && (!selected || weight == 0.f)) {
            if (!selected) clip = ModelClipSample{index, 0.};
            changed = true;
        }
        if (selected) ImGui::SetItemDefaultFocus();
        ImGui::PopID();
    }
    ImGui::EndCombo();
    return changed;
}

bool drawAnimationTime(const char* label, const ModelAsset& asset, std::optional<ModelClipSample>& clip) {
    if (!clip) return false;
    constexpr double start = 0.;
    const auto duration = asset.animations[clip->clip].durationSeconds;
    ImGui::BeginDisabled(duration <= start);
    const bool changed = ImGui::SliderScalar(label, ImGuiDataType_Double, &clip->seconds, &start, &duration, "%.3f");
    ImGui::EndDisabled();
    return changed;
}

bool changePlayback(ProjectDocument& document, Scene& scene, SceneNode::Id root, ModelPlaybackState next) {
    if (ImGui::IsMouseDown(0)) return document.playbackPreview().update(root, next);
    return editPlayback(document.history(), scene, root, std::move(next));
}

void drawModelAnimation(Scene& scene, SceneNode::Id selected, ProjectDocument& document, bool editable) {
    const auto* playback = scene.modelPlayback(selected);
    if (!playback || playback->asset().animations.empty() ||
        !ImGui::CollapsingHeader(uiText("Animation"), ImGuiTreeNodeFlags_DefaultOpen)) return;
    const auto& asset = playback->asset();
    auto state = playback->state();
    auto& sample = state.sample;
    // 端点处另一轨既不求姿也不走时。点选该轨的动作时切过去，混合中则保留手调比例。
    bool changed = chooseAnimationClip(uiText("Clip A"), asset, sample.first, 1.f - sample.blend);
    if (changed && sample.first && sample.blend == 1.f) sample.blend = 0.f;
    changed |= drawAnimationTime(uiText("Time A (s)"), asset, sample.first);
    if (chooseAnimationClip(uiText("Clip B"), asset, sample.second, sample.blend)) {
        if (sample.second && sample.blend == 0.f) sample.blend = 1.f;
        changed = true;
    }
    changed |= drawAnimationTime(uiText("Time B (s)"), asset, sample.second);
    changed |= ImGui::SliderFloat(uiText("Blend A to B"), &sample.blend, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);

    const auto hasPlayingClip = [&] {
        return (state.sample.first && state.sample.blend < 1.f) || (state.sample.second && state.sample.blend > 0.f);
    };
    if (ImGui::Button(state.playing ? uiText("Pause") : uiText("Play"))) {
        state.playing = !state.playing;
        if (state.playing && !hasPlayingClip()) {
            state.sample.first = ModelClipSample{0, 0.};
            state.sample.blend = 0.f;
        }
        changed = true;
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(state.playing || !hasPlayingClip() || state.rate == 0.);
    const bool step = ImGui::Button(uiText("Step 1/30 s"));
    ImGui::EndDisabled();
    sameLineIfFits(uiText("Loop"), true);
    changed |= ImGui::Checkbox(uiText("Loop"), &state.looping);
    constexpr double slow = .1, fast = 4.;
    changed |= ImGui::SliderScalar(uiText("Playback Speed"), ImGuiDataType_Double, &state.rate,
        &slow, &fast, "%.2f x", ImGuiSliderFlags_AlwaysClamp);

    // 控件禁用同时阻断指针和视觉反馈，提交前仍须拒绝上一帧排队的键盘激活。
    if (!editable) return;
    const auto root = scene.modelPlaybackRootId(selected);
    if (changed && !changePlayback(document, scene, root, std::move(state)))
        ImGui::TextDisabled(uiText("Could not apply animation state"));
    else if (!changed && step) {
        auto next = playback->stepped(1. / (30. * std::abs(state.rate)));
        if (!next || !editPlayback(document.history(), scene, root, std::move(*next)))
            ImGui::TextDisabled(uiText("Could not step animation"));
    }
}

void drawModelMorph(Scene& scene, SceneNode::Id selected, const Mesh& mesh, ProjectDocument& document, bool editable) {
    const auto binding = scene.modelMorphAttachment(selected, mesh.slotId());
    const auto* playback = binding ? scene.modelPlayback(selected) : nullptr;
    if (!playback || !ImGui::CollapsingHeader(uiText("Morph Targets"))) return;
    const auto& weights = playback->pose()->nodes[binding->node].morphWeights[binding->attachment];
    const auto& targets = mesh.source->deformation->morphTargets;
    auto state = playback->state();
    bool changed = false;
    for (std::size_t i = 0; i < weights.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        float weight = weights[i];
        const float minimum = (std::min)(-1.f, weight), maximum = (std::max)(1.f, weight);
        const ModelMorphKey key{binding->node, binding->attachment, i};
        const auto name = animationItemLabel(targets[i].name, uiText("Target "), i);
        if (ImGui::SliderFloat(name.c_str(), &weight, minimum, maximum, "%.3f")) {
            state.morphOverrides[key] = weight;
            changed = true;
        }
        if (state.morphOverrides.count(key) && ImGui::SmallButton(uiText("Use Animation"))) {
            state.morphOverrides.erase(key);
            changed = true;
        }
        ImGui::PopID();
    }
    if (editable && changed && !changePlayback(document, scene, scene.modelPlaybackRootId(selected), std::move(state)))
        ImGui::TextDisabled(uiText("Could not apply morph weight"));
}
}

void EditorUI::drawInspector(PanelContext& ui) {
    auto& scene = ui.scene;
    auto& document = ui.document;
    auto& history = document.history();
    auto& frameOptions = ui.options;
    auto& assetManager = ui.assets;
    auto& textures = ui.textures;
    const auto pinned = selection_.locked();
    const auto target = pinned.node ? pinned : selection_.primary();
    auto* selectedObject = scene.findNode(target.node);
    auto* selectedMesh = target.mesh(scene);
    auto& inspectedFace = pinned.node ? lockedFace_ : face_;
    const auto& frame = ui.frame;
    const bool scenePresented = ui.presentation.content == EditorDisplayContent::Scene;
    if (!inspector_.status().empty())
        ImGui::TextColored({1.f, .65f, .3f, 1.f}, "%s", inspector_.status().c_str());
    if (transformRejected_) ImGui::TextWrapped("%s", uiText("Transform rejected"));
    if (!selectedObject) {
        ImGui::TextWrapped(uiText("Select a scene object to inspect its properties."));
        return;
    }
    const auto rememberFace = [&] {
        if (!inspectedFace.index || !selectedObject || !selectedMesh) return;
        inspectedFace.target = MeshTarget::capture(scene, *selectedObject, *selectedMesh);
        inspectedFace.range = selectedMesh->range;
        inspectedFace.lod = selectedMesh->lod();
    };
    const auto checkFace = [&] { inspectedFace.validate(scene, selectedMesh); };
    ImGui::TextWrapped("%s", nodeCaption(*selectedObject));
    const auto* lock = uiText(pinned.node ? "Unlock" : "Lock");
    sameLineIfFits(lock);
    if (ImGui::SmallButton(lock)) {
        selection_.toggleLock();
        if (selection_.locked().node) lockedFace_ = face_;
    }
    if (!pinned.node && selection_.items().size() > 1) {
        ImGui::TextDisabled(uiText("%d selected"), static_cast<int>(selection_.items().size()));
        ImGui::TextWrapped("%s", uiText("Batch transform hint"));
        ImGui::BeginDisabled(!scenePresented || frame.displayLensRemapsCoordinates || activeGizmoAxis_ >= 0);
        if (inspector_.drawBatch(scene, selection_, document.materialPreview())) frameOptions.resetMotionHistory = true;
        ImGui::EndDisabled();
        return;
    }
    if (!pinned.node && !target.slot && document.isObjectRoot(target.node)) {
        const char* label = uiText("Delete object");
        sameLineIfFits(label);
        ImGui::PushID(std::to_string(target.node).c_str());
        ImGui::BeginDisabled(!scenePresented || frame.displayLensRemapsCoordinates || dragging(document));
        const bool remove = ImGui::SmallButton(label);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", uiText("Delete subtree hint"));
        ImGui::EndDisabled();
        ImGui::PopID();
        if (remove) {
            deleteSelection(ui);
            return;
        }
    }
    if (selectedMesh && selectedMesh->name != selectedObject->GetName())
        ImGui::TextWrapped(uiText("Mesh  %s"), meshCaption(*selectedMesh));
    checkFace();
    if (!selectedMesh) ImGui::TextDisabled("%s", uiText("Node selection"));
    else if (assetDrag_ && assetMoved_) {
        ImGui::Button(uiText("Drop base material here"), {ImGui::GetContentRegionAvail().x, 0});
    } else if (inspectedFace.index) ImGui::TextDisabled(uiText("Selected face %u"), *inspectedFace.index);
    else if (selectedMesh->geometryAsset() && selectedMesh->geometryAsset()->deformation)
        ImGui::TextDisabled("%s", uiText("Posed bounds only"));
    else ImGui::TextDisabled("%s", uiText("Whole mesh slot"));
    if (selectedMesh) {
        // 槽提示行沿用检查器可见裁剪区。下一帧松开时只认这次实际呈现的范围。
        auto* draw = ImGui::GetWindowDrawList();
        const auto start = ImGui::GetItemRectMin();
        const auto clip = draw->GetClipRectMin();
        const auto end = draw->GetClipRectMax();
        const ImVec2 low((std::max)(start.x, clip.x), (std::max)(start.y, clip.y));
        const ImVec2 high(end.x, (std::min)(ImGui::GetItemRectMax().y, end.y));
        if (high.x > low.x && high.y > low.y) {
            materialSlotRect_ = {{int(low.x), int(low.y)}, {int(high.x - low.x), int(high.y - low.y)}};
            if (assetDrag_ && assetMoved_)
                draw->AddRect(low, high, ImGui::GetColorU32(ImGuiCol_CheckMark), 2.f);
        }
    }
    auto& lights = document.lighting();
    const auto id = selectedObject->getId();
    const bool managed = lights.owns(id);
    const bool blockInspector = !scenePresented || frame.displayLensRemapsCoordinates || cancelInspectorDrag_;
    if (managed && !selectedMesh && (selectedObject->getLight() || selectedObject->getFogMedium())) {
        ImGui::PushID(std::to_string(id).c_str());
        const auto before = LightingState::capture(*selectedObject);
        auto next = before;
        ImGui::BeginDisabled(blockInspector);
        const bool copy = ImGui::Button(uiText("Duplicate component"));
        ImGui::SameLine();
        const bool remove = ImGui::Button(uiText("Remove component"));
        if (!selectedObject->getMeshes().empty()) ImGui::TextWrapped("%s", uiText("Emitter mesh is retained"));
        const auto prior = frameOptions;
        const bool changed = lightingFields(next, frameOptions, frame);
        document.effects().acceptPanel(prior, false, blockInspector);
        ImGui::EndDisabled();
        ImGui::PopID();
        if (copy) {
            next.position.x += .4f;
            if (const auto duplicate = lights.add(next)) {
                selection_.choose(scene, {duplicate});
                face_.index.reset();
                frameOptions.resetMotionHistory = true;
            }
        } else if (remove && lights.remove(id)) {
            selection_.sync(scene);
            frameOptions.resetMotionHistory = true;
        } else if (changed && !(before == next)) {
            const bool dragging = ImGui::IsMouseDown(ImGuiMouseButton_Left);
            const bool applied = dragging ? lights.preview(id, next) : lights.edit(id, before, next);
            if (applied) frameOptions.resetMotionHistory = true;
            else ImGui::TextWrapped("%s", uiText("Invalid light or fog settings"));
        }
        return;
    }
    if (!selectedMesh) {
        const bool canSelect = !blockInspector && !pinned.node && !selection_.locked().node && !dragging(document);
        if (const auto slot = meshInspector_.drawSlots(scene, *selectedObject, canSelect)) {
            // 定位始终是单选，不沿用视口的 Ctrl/Shift。下一帧由现有材质检查器决定编辑作用域。
            selection_.choose(scene, *slot);
            face_ = {};
            locatedSlot_ = *slot;
            for (auto* p = scene.findNode(slot->node); p; p = p->getParent()) revealParents_.insert(p->getId());
            search_[0] = 0;
            ImGui::SetScrollY(0.f);
            return;
        }
    }
    bool visible = selectedObject->isVisibleSelf();
    if (ImGui::Checkbox(uiText("Visible"), &visible)) {
        if (managed) {
            const auto before = LightingState::capture(*selectedObject);
            auto next = before;
            next.visible = visible;
            lights.edit(id, before, next);
        } else {
            transformRejected_ = !document.transforms().setVisible(*selectedObject, visible);
        }
    }

    ImGui::BeginDisabled(blockInspector || document.previewing());
    drawEffectInspector(scene, document, *selectedObject, pinned.node != 0);
    ImGui::EndDisabled();
    const bool playbackEditable = !blockInspector && (!document.previewing() || document.playbackPreview().active());
    ImGui::BeginDisabled(!playbackEditable);
    drawModelAnimation(scene, selectedObject->getId(), document, playbackEditable);
    if (selectedMesh) drawModelMorph(scene, selectedObject->getId(), *selectedMesh, document, playbackEditable);
    ImGui::EndDisabled();
    const bool materialFirst = materialFirst_ || (locatedSlot_.slot && locatedSlot_ == target);
    // 网格和材质检查器共用实际检查的槽。锁定时它可能属于主选以外的节点。
    const auto inspectedSlot = selectedMesh ? MeshTarget::capture(scene, *selectedObject, *selectedMesh) : MeshTarget{};
    const auto drawMaterial = [&] {
        if (!selectedMesh || !ImGui::CollapsingHeader(uiText("Material"), ImGuiTreeNodeFlags_DefaultOpen)) return;
        if (frame.sceneSamples > 1) {
            const auto material = selectedMesh->resolvedMaterial();
            if (material.effectiveToonOutlineWidth() > 0.f)
                ImGui::TextDisabled(uiText("Toon outline requires single-sample scene depth"));
        }
        if (inspector_.draw(scene, inspectedSlot, history, scenePresented, &textures, &document.materialPreview()))
            frameOptions.resetMotionHistory = true;
    };
    if (materialFirst) drawMaterial();
    // 载入、撤销和重做都可能切换当前级别，面板提交前须再次核对面号。
    checkFace();
    if (selectedMesh && ImGui::CollapsingHeader(uiText("Mesh"), ImGuiTreeNodeFlags_DefaultOpen)) {
        const auto previousFace = inspectedFace.index;
        if (meshInspector_.draw(scene, inspectedSlot, history, assetManager, inspectedFace.index))
            frameOptions.resetMotionHistory = true;
        if (previousFace != inspectedFace.index) rememberFace();
        // 锁定期间检查器独立保存范围，主选与锁定项相同才同步视口。
        if (pinned.node && pinned == selection_.primary()) face_ = inspectedFace;
    }
    if (!materialFirst) drawMaterial();
    const auto* effect = document.nodeEffect(id);
    if (effect && isWeather(effect->weather) && selectedObject->getChildren().empty()) return;
    if (ImGui::CollapsingHeader(uiText("Transform"), ImGuiTreeNodeFlags_DefaultOpen)) {
        const auto* placement = target.transformNode(scene);
        if (!placement) return;
        if (placement != selectedObject)
            ImGui::TextWrapped(uiText("Transform model root  %s"), nodeCaption(*placement));
        ImGui::BeginDisabled(blockInspector || activeGizmoAxis_ >= 0);
        NodeTransform value(*placement);
        bool changed = ImGui::DragFloat3(fieldLabel(uiText("Position")).c_str(), &value.position.x, .05f);
        changed |= ImGui::DragFloat3(fieldLabel(uiText("Rotation")).c_str(), &value.rotation.x, .5f);
        changed |= ImGui::DragFloat3(fieldLabel(uiText("Scale")).c_str(), &value.scale.x, .05f, .01f, 100.f);
        ImGui::EndDisabled();
        if (changed) {
            if (managed) {
                const auto original = LightingState::capture(*selectedObject);
                auto next = original;
                next.position = value.position;
                next.rotation = value.rotation;
                next.scale = value.scale;
                transformRejected_ = !(pointerInput_.leftDown ? lights.preview(id, next) : lights.edit(id, original, next));
            } else {
                auto& transforms = document.transforms();
                transformRejected_ = !transforms.previewPlacementLocal(target, value) ||
                    (!pointerInput_.leftDown && !transforms.finish(true));
            }
            if (transformRejected_) cancelInspectorDrag_ = pointerInput_.leftDown;
        }
    }
}

}
