#include "WorkbenchText.h"
#include "InspectorLayout.h"
#include "LightingInspector.h"
#include "WorkspaceDock.h"
#include "EditorUI.h"
#include "WorkbenchInput.h"
#include <Application/ProjectAnimation.h>
#include <Application/ViewerProfiler.h>
#include <Application/ViewerMemory.h>
#include <Application/ViewerGraph.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuiFileDialog.h>

#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Base/Logger.h>
#include <Engine/Scene/Mesh.h>
#include <Engine/Assets/Material.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Renderer/RenderQueue.h>
#include <Engine/Renderer/Renderer.h>

#include <glm/gtc/matrix_inverse.hpp>
#include <unordered_map>

#include <array>
#include <cfloat>
#include <cstdio>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace realtimerenderingengine {

namespace {
// 颜色弹窗自己可以持有连续手势。其他窗口（例如关闭项目的确认框）不能接手这次编辑。
ImGuiID effectPopup(bool requireActiveControl) {
    const auto* context = ImGui::GetCurrentContext();
    if (!context || context->OpenPopupStack.empty()) return 0;
    const auto& top = context->OpenPopupStack.back();
    if (requireActiveControl && (!top.Window || top.Window != context->ActiveIdWindow)) return 0;
    return top.PopupId;
}


const std::array<ImU32, 3> kAxisColors = {
    IM_COL32(235, 75, 75, 255), IM_COL32(90, 220, 110, 255), IM_COL32(80, 140, 245, 255)
};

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

bool clipPointToScreen(const glm::vec4& clip, const WorkspaceRect& image, ImVec2& screenPoint) {
    if (!(clip.w > 1e-5f)) return false;
    const glm::vec3 ndc = glm::vec3(clip) / clip.w;
    if (!std::isfinite(ndc.x) || !std::isfinite(ndc.y)) return false;
    screenPoint.x = (ndc.x * 0.5f + 0.5f) * image.size.x + image.origin.x;
    screenPoint.y = (0.5f - ndc.y * 0.5f) * image.size.y + image.origin.y;
    return true;
}

bool projectWorldPoint(const glm::vec3& worldPoint, const glm::mat4& viewProjection,
    const WorkspaceRect& image, ImVec2& screenPoint) {
    return clipPointToScreen(viewProjection * glm::vec4(worldPoint, 1.0f), image, screenPoint);
}

// 引擎稳定投影的六个半空间均为 w ± 分量 >= 0。只裁剪原边，不把裁剪面上的连线画成网格边。
bool clipFaceEdge(glm::dvec4& a, glm::dvec4& b) {
    for (int axis = 0; axis < 3; ++axis) {
        for (double sign : {-1., 1.}) {
            const auto da = a.w + sign * a[axis];
            const auto db = b.w + sign * b[axis];
            if (!std::isfinite(da) || !std::isfinite(db) || (da < 0 && db < 0)) return false;
            if (da < 0) a = glm::mix(a, b, da / (da - db));
            else if (db < 0) b = glm::mix(a, b, da / (da - db));
        }
    }
    return true;
}

void drawSelectedFace(const SceneNode& node, const Mesh& mesh, std::uint32_t face, const CameraView& view,
    const WorkspaceRect& image) {
    const auto& asset = mesh.geometryAsset();
    if (!asset || face >= asset->indices.size() / 3) return;
    const auto transform = glm::dmat4(view.viewProjection()) * glm::dmat4(node.getTransform().worldMatrix());
    glm::dvec4 points[3];
    for (unsigned i = 0; i < 3; ++i) {
        const auto index = asset->indices[3 * face + i];
        if (index >= asset->vertices.size()) return;
        points[i] = transform * glm::dvec4(asset->vertices[index].position, 1);
    }
    for (unsigned i = 0; i < 3; ++i) {
        auto a = points[i];
        auto b = points[(i + 1) % 3];
        ImVec2 start, end;
        if (clipFaceEdge(a, b) && clipPointToScreen(glm::vec4(a), image, start) &&
            clipPointToScreen(glm::vec4(b), image, end))
            ImGui::GetBackgroundDrawList()->AddLine(start, end, IM_COL32(255, 191, 46, 240), 2.f);
    }
}

// 图标只在工作台绘制。拾取和绘制共用相同的逻辑像素半径与稳定投影。
SceneNode::Id lightIcons(Scene& scene, const CameraView& view, const WorkspaceRect& image, float scale, bool draw, glm::vec2 mouse = {}) {
    auto* list = draw ? ImGui::GetForegroundDrawList() : nullptr;
    const auto projection = view.viewProjection();
    SceneNode::Id hit = 0;
    const float r = 9.f * scale;
    const auto low = list ? list->GetClipRectMin() : ImVec2{};
    const auto high = list ? list->GetClipRectMax() : ImVec2{};
    // 保留外圈与抗锯齿边缘。拾取仍按原逻辑像素半径判断，不受绘制裁剪区影响。
    const float padding = r + 2.f * scale + 2.f;
    float best = (r + 3.f) * (r + 3.f);
    for (const auto* node : scene.getVisibleRenderNodes()) {
        const auto& light = node->getLight();
        if (!light) continue;
        ImVec2 p;
        const auto clip = projection * node->getTransform().worldMatrix()[3];
        if (!clipPointToScreen(clip, image, p) || std::abs(clip.z) > clip.w) continue;
        if (!list) {
            if (!node->isPickable()) continue;
            const float d = (p.x - mouse.x) * (p.x - mouse.x) + (p.y - mouse.y) * (p.y - mouse.y);
            if (d <= best) {
                hit = node->getId();
                best = d;
            }
            continue;
        }
        if (p.x + padding < low.x || p.x - padding > high.x ||
            p.y + padding < low.y || p.y - padding > high.y) continue;
        const auto ink = light->enabled ? IM_COL32(255, 211, 100, 255) : IM_COL32(153, 162, 176, 255);
        list->AddCircleFilled(p, r + 2.f * scale, IM_COL32(20, 24, 30, 220));
        const auto at = [&](float x, float y) { return ImVec2(p.x + x * r, p.y + y * r); };
        if (light->type == LightType::Spot) {
            list->AddTriangle(at(-.45f, -.35f), at(.9f, -.65f), at(.55f, .85f), ink, 1.6f * scale);
            list->AddCircleFilled(at(-.45f, -.35f), .33f * r, ink);
        } else {
            list->AddCircleFilled(p, .43f * r, ink);
            const int count = light->type == LightType::Direction ? 8 : 4;
            for (int i = 0; i < count; ++i) {
                const auto a = 6.2831853f * i / count;
                const float x = std::cos(a), y = std::sin(a);
                list->AddLine(at(.65f * x, .65f * y), at(x, y), ink, 1.5f * scale);
            }
        }
    }
    return hit;
}

void drawLightingExtent(const SceneNode& node, const CameraView& view, const WorkspaceRect& image) {
    if (!node.getLight() && !node.getFogMedium()) return;
    auto* draw = ImGui::GetForegroundDrawList();
    const auto& world = node.getTransform().worldMatrix();
    const auto projection = glm::dmat4(view.viewProjection());
    const auto line = [&](glm::vec3 a, glm::vec3 b, ImU32 color) {
        auto p = projection * glm::dvec4(a, 1.);
        auto q = projection * glm::dvec4(b, 1.);
        ImVec2 u, v;
        if (clipFaceEdge(p, q) && clipPointToScreen(glm::vec4(p), image, u) && clipPointToScreen(glm::vec4(q), image, v))
            draw->AddLine(u, v, color, 1.4f);
    };
    const auto ring = [&](glm::vec3 center, glm::vec3 u, glm::vec3 v, ImU32 color) {
        auto previous = center + u;
        for (int i = 1; i <= 48; ++i) {
            const float a = 6.2831853f * i / 48.f;
            const auto next = center + std::cos(a) * u + std::sin(a) * v;
            line(previous, next, color);
            previous = next;
        }
    };
    const auto center = glm::vec3(world[3]);
    if (const auto& fog = node.getFogMedium()) {
        const ImU32 color = IM_COL32(117, 211, 237, 190);
        const glm::mat3 axes(world);
        for (int i = 0; i < 3; ++i) {
            const auto u = axes[(i + 1) % 3], v = axes[(i + 2) % 3];
            if (fog->shape == FogMediumShape::Sphere) ring(center, u, v, color);
            else for (float x : {-1.f, 1.f}) for (float y : {-1.f, 1.f}) {
                const auto base = center + x * u + y * v;
                line(base - axes[i], base + axes[i], color);
            }
        }
    }
    if (!node.getLight()) return;
    const auto& light = *node.getLight();
    const ImU32 color = IM_COL32(255, 211, 100, 190);
    if (light.type == LightType::Point) {
        const glm::mat3 axes(light.range);
        for (int i = 0; i < 3; ++i) ring(center, axes[i], axes[(i + 1) % 3], color);
        return;
    }
    const auto direction = node.worldLightDirection();
    if (!direction) return;
    const auto axis = *direction;
    line(center, center + axis * (light.type == LightType::Spot ? light.range : 2.f), color);
    if (light.type == LightType::Direction) return;
    const auto u = glm::normalize(glm::cross(axis, std::abs(axis.y) < .9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0)));
    const auto v = glm::cross(axis, u);
    // 有效距离是球半径。半角对应的圆位于球面上，不能把半径直接当作锥高。
    for (const float angle : {light.innerAngle, light.outerAngle}) {
        const auto base = center + axis * (light.range * std::cos(glm::radians(angle)));
        const auto radius = light.range * std::sin(glm::radians(angle));
        ring(base, u * radius, v * radius, color);
        for (const auto delta : {u, -u, v, -v}) line(center, base + radius * delta, color);
    }
}

float distanceToSegment(const ImVec2& point, const ImVec2& a, const ImVec2& b) {
    const ImVec2 ab(b.x - a.x, b.y - a.y);
    const float lengthSquared = ab.x * ab.x + ab.y * ab.y;
    if (lengthSquared < 1e-4f) return std::sqrt((point.x - a.x) * (point.x - a.x) + (point.y - a.y) * (point.y - a.y));
    const float t = glm::clamp(((point.x - a.x) * ab.x + (point.y - a.y) * ab.y) / lengthSquared, 0.0f, 1.0f);
    const float dx = point.x - (a.x + ab.x * t);
    const float dy = point.y - (a.y + ab.y * t);
    return std::sqrt(dx * dx + dy * dy);
}

bool intersectMouseRayPlane(const CameraView& view, const glm::vec2& mousePosition,
    const glm::vec2& viewportSize, const glm::vec3& planePoint,
    const glm::vec3& planeNormal, glm::vec3& intersection) {
    glm::vec3 rayOrigin;
    glm::vec3 rayDirection;
    if (!view.screenRay(mousePosition, viewportSize, rayOrigin, rayDirection)) return false;
    const float denominator = glm::dot(planeNormal, rayDirection);
    // 相机几乎沿旋转平面观察时，求交距离不稳定，拒绝起拖或取消本次预览。
    if (glm::abs(denominator) < 1e-5f) return false;
    const float distance = glm::dot(planePoint - rayOrigin, planeNormal) / denominator;
    if (distance < 0.0f) return false;
    intersection = rayOrigin + rayDirection * distance;
    return true;
}

void drawSelectionOutline(ImDrawList* drawList, const glm::mat4& viewProjection,
    const WorkspaceRect& image, const Bounds& bounds) {
    if (!bounds.isValid()) return;

    const glm::vec3 min = bounds.min;
    const glm::vec3 max = bounds.max;
    const std::array<glm::vec3, 8> corners = {{
        {min.x, min.y, min.z}, {max.x, min.y, min.z}, {max.x, max.y, min.z}, {min.x, max.y, min.z},
        {min.x, min.y, max.z}, {max.x, min.y, max.z}, {max.x, max.y, max.z}, {min.x, max.y, max.z}
    }};
    std::array<ImVec2, 8> projected;
    std::array<bool, 8> visible = {};
    for (size_t index = 0; index < corners.size(); ++index) {
        visible[index] = projectWorldPoint(corners[index], viewProjection, image, projected[index]);
    }
    constexpr int edges[][2] = {
        {0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6}, {6, 7}, {7, 4},
        {0, 4}, {1, 5}, {2, 6}, {3, 7}
    };
    for (const auto& edge : edges) {
        if (visible[edge[0]] && visible[edge[1]]) {
            drawList->AddLine(projected[edge[0]], projected[edge[1]], IM_COL32(255, 185, 40, 255), 2.0f);
        }
    }
}

// 从中间省略，保留名称尾部的序号。截取点始终位于 UTF-8 字符边界。
std::string compactLabel(const std::string& text, float width) {
    if (ImGui::CalcTextSize(text.c_str()).x <= width) return text;
    std::size_t left = 0, right = text.size();
    auto available = width - ImGui::CalcTextSize("...").x;
    bool front = true;
    while (left < right) {
        std::size_t start = front ? left : right - 1;
        std::size_t end = front ? left + 1 : right;
        if (front) {
            while (end < right && (text[end] & 0xc0) == 0x80) ++end;
        } else {
            while (start > left && (text[start] & 0xc0) == 0x80) --start;
        }
        available -= ImGui::CalcTextSize(text.data() + start, text.data() + end).x;
        if (available < 0.f) break;
        if (front) left = end;
        else right = start;
        front = !front;
    }
    return text.substr(0, left) + "..." + text.substr(right);
}

} // 匿名命名空间结束

void EditorUI::drawHierarchyNode(Scene& scene, SceneNode& object,
    ProjectDocument& document, bool filtered) {
    if (filtered && !matchingNodes_.count(object.getId())) return;
    const auto& meshes = object.getMeshes();
    const auto& children = object.getChildren();
    const bool hasChildren = !children.empty() || !meshes.empty();
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth;
    if (!hasChildren) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (selection_.contains(object.getId())) flags |= ImGuiTreeNodeFlags_Selected;
    flags |= ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_NoAutoOpenOnLog;

    const std::string name = object.GetName().empty() ? uiText("SceneNode") : nodeCaption(object);
    ImGui::PushID(std::to_string(object.getId()).c_str());
    bool visible = object.isVisibleSelf();
    if (ImGui::Checkbox("##Visible", &visible)) {
        if (document.lighting().owns(object.getId())) {
            const auto before = LightingState::capture(object);
            auto next = before;
            next.visible = visible;
            document.lighting().edit(object.getId(), before, next);
        } else {
            transformRejected_ = !document.transforms().setVisible(object, visible);
        }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", visible ? uiText("Hide node") : uiText("Show node"));
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    const bool dim = !visible || (filtered && name.find(search_) == std::string::npos &&
        object.GetName().find(search_) == std::string::npos);
    if (dim) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    const auto caption = compactLabel(name, ImGui::GetContentRegionAvail().x - ImGui::GetTreeNodeToLabelSpacing());
    if ((filtered && !children.empty()) || revealParents_.count(object.getId())) ImGui::SetNextItemOpen(true);
    const bool isOpen = ImGui::TreeNodeEx(filtered ? "match" : "node", flags, "%s", caption.c_str());
    if (dim) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) {
        if (!object.GetName().empty() && object.GetName() != name)
            ImGui::SetTooltip("%s\n%s", name.c_str(), object.GetName().c_str());
        else ImGui::SetTooltip("%s", name.c_str());
    }
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
        // 节点选择与网格选择是两种层级：选节点不会暗中替换为第一个 Mesh。
        choose(scene, {object.getId()});
    }

    if (isOpen && hasChildren) {
        for (size_t index = 0; index < meshes.size(); ++index) {
            Mesh* mesh = meshes[index].get();
            std::string meshName = mesh->name.empty() ? uiText("Mesh") : meshCaption(*mesh);
            meshName += uiText("  [slot ") + std::to_string(mesh->slotId()) + "]";
            if (!mesh->visible) meshName += uiText(" (hidden)");
            if (!mesh->gpuResource()) meshName += uiText(" (missing)");
            ImGui::PushID(std::to_string(mesh->slotId()).c_str());
            const auto label = compactLabel(meshName, ImGui::GetContentRegionAvail().x);
            const SelectionItem slot{object.getId(), mesh->slotId()};
            if (ImGui::Selectable(label.c_str(), selection_.primary() == slot)) choose(scene, slot);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", meshName.c_str());
            ImGui::PopID();
        }
        for (const auto& child : children) {
            drawHierarchyNode(scene, *child, document, filtered);
        }
        ImGui::TreePop();
    }
    ImGui::PopID();
}

namespace {
constexpr int kUniformScaleHandle = 3;
constexpr int kRingSegments = 48;

// 平移、缩放只需要一条线段。旋转环使用相同的屏幕折线做绘制和拾取，避免每帧分配。
struct GizmoPath {
    std::array<ImVec2, kRingSegments + 1> points;
    int count = 0;
};

using GizmoPaths = std::array<GizmoPath, 3>;

void projectGizmoPaths(GizmoPaths& paths, const glm::vec3& pivot, const ImVec2& screenPivot,
    const glm::mat3& axes, float length, TransformTool tool, const glm::mat4& viewProjection,
    const WorkspaceRect& image) {
    for (int axis = 0; axis < 3; ++axis) {
        auto& path = paths[axis];
        ImVec2 end;
        if (!projectWorldPoint(pivot + axes[axis] * length, viewProjection, image, end)) continue;
        if (tool != TransformTool::Rotate) {
            path.points[0] = screenPivot;
            path.points[1] = end;
            path.count = 2;
            continue;
        }
        const float radius = length * .82f;
        for (int i = 0; i <= kRingSegments; ++i) {
            const float angle = (static_cast<float>(i) / kRingSegments) * glm::two_pi<float>();
            const auto point = pivot + radius *
                (std::cos(angle) * axes[(axis + 1) % 3] + std::sin(angle) * axes[(axis + 2) % 3]);
            if (projectWorldPoint(point, viewProjection, image, path.points[path.count])) ++path.count;
        }
    }
}

int hitGizmo(const GizmoPaths& paths, const ImVec2& pivot, TransformTool tool,
    const ImVec2& mouse, float radius) {
    // 等比缩放的中心手柄优先于从中心出发的三条轴。
    if (tool == TransformTool::Scale && glm::length(glm::vec2(mouse.x - pivot.x, mouse.y - pivot.y)) < radius)
        return kUniformScaleHandle;
    int nearest = -1;
    float best = radius;
    for (int axis = 0; axis < 3; ++axis) {
        const auto& path = paths[axis];
        for (int i = 1; i < path.count; ++i) {
            const float distance = distanceToSegment(mouse, path.points[i - 1], path.points[i]);
            if (distance < best) {
                best = distance;
                nearest = axis;
            }
        }
    }
    return nearest;
}

void drawGizmo(ImDrawList* list, const GizmoPaths& paths, const ImVec2& pivot,
    TransformTool tool, int active, float scale) {
    const auto square = [&](ImVec2 center, float radius, ImU32 color) {
        list->AddRectFilled(ImVec2(center.x - radius, center.y - radius),
            ImVec2(center.x + radius, center.y + radius), color);
    };
    const ImU32 highlight = IM_COL32(255, 220, 70, 255);
    const ImU32 center = IM_COL32(240, 240, 240, 255);
    const float thickness = (tool == TransformTool::Rotate ? 2.5f : 3.f) * scale;
    for (int axis = 0; axis < 3; ++axis) {
        const auto& path = paths[axis];
        if (path.count < 2) continue;
        const ImU32 color = active == axis ? highlight : kAxisColors[axis];
        for (int i = 1; i < path.count; ++i)
            list->AddLine(path.points[i - 1], path.points[i], color, thickness);
        if (tool == TransformTool::Rotate) continue;
        const auto end = path.points[1];
        if (tool == TransformTool::Scale) {
            square(end, 5.f * scale, color);
            continue;
        }
        const glm::vec2 axisDirection(end.x - pivot.x, end.y - pivot.y);
        const float length = glm::length(axisDirection);
        if (length <= 1.e-4f) continue;
        const auto direction = axisDirection / length;
        const glm::vec2 perpendicular(-direction.y, direction.x);
        const ImVec2 base(end.x - direction.x * 14.f * scale, end.y - direction.y * 14.f * scale);
        list->AddTriangleFilled(end,
            ImVec2(base.x + perpendicular.x * 6.f * scale, base.y + perpendicular.y * 6.f * scale),
            ImVec2(base.x - perpendicular.x * 6.f * scale, base.y - perpendicular.y * 6.f * scale), color);
    }
    if (tool == TransformTool::Scale)
        square(pivot, 6.f * scale, active == kUniformScaleHandle ? highlight : center);
    else
        list->AddCircleFilled(pivot, 5.f * scale, center);
}
} // 匿名命名空间结束

bool EditorUI::applyGizmoDelta(ProjectTransforms& transforms, const CameraView& view, const glm::vec2& viewportSize,
    const glm::vec2& mousePosition) {
    const ImVec2 pointer(pointerInput_.pointer.x, pointerInput_.pointer.y);
    if (!transforms.matches(selection_.items()) || !ImGui::IsMousePosValid(&pointer)) return false;
    TransformDelta delta{gizmoOperation_, dragPivot_, gizmoAxisWorld_, 0.f, snap_};
    if (gizmoOperation_ == GizmoOperation::Rotate) {
        glm::vec3 hit;
        if (!intersectMouseRayPlane(view, mousePosition, viewportSize, dragPivot_, gizmoRotationPlaneNormal_, hit) ||
            glm::length(hit - dragPivot_) < 1.e-4f) return false;
        const auto current = glm::normalize(hit - dragPivot_);
        // 右手系有符号夹角使用起拖时的世界轴与主选原点，不能随着预览的旋转漂移。
        delta.amount = glm::degrees(std::atan2(glm::dot(gizmoRotationPlaneNormal_,
            glm::cross(gizmoRotationStartVector_, current)), glm::dot(gizmoRotationStartVector_, current)));
    } else {
        const float pixels = glm::dot(mousePosition - gizmoDragStartMouse_, gizmoDragAxisScreen_);
        delta.amount = gizmoOperation_ == GizmoOperation::Scale
            ? (std::max)(.01f, 1.f + pixels * .01f) : pixels * gizmoWorldPerPixel_;
    }
    return transforms.preview(delta);
}

bool EditorUI::transformGizmo(const Scene& scene, const Bounds& selectionBounds, const CameraView& view,
    const WorkspaceRect& image, float uiScale, ProjectDocument* input) {
    const glm::mat4 viewProjection = view.viewProjection();
    auto* drawList = input ? nullptr : ImGui::GetForegroundDrawList();
    if (drawList) drawSelectionOutline(drawList, viewProjection, image, selectionBounds);
    if (gizmoOperation_ == GizmoOperation::Select) return false;

    const auto* object = selection_.primary().transformNode(scene);
    if (!object) return false;
    const auto axes = transformAxes(*object, space_);
    if (!axes) return false;
    gizmoPivot_ = glm::vec3(object->getTransform().worldMatrix()[3]);
    ImVec2 pivot;
    if (!projectWorldPoint(gizmoPivot_, viewProjection, image, pivot)) return false;
    const float axisLength = glm::max(glm::length(view.position - gizmoPivot_), .25f) * .16f;
    GizmoPaths paths;
    projectGizmoPaths(paths, gizmoPivot_, pivot, *axes, axisLength, gizmoOperation_, viewProjection, image);
    if (drawList) {
        drawGizmo(drawList, paths, pivot, gizmoOperation_, activeGizmoAxis_, uiScale);
        return false;
    }

    const ImVec2 mouse(pointerInput_.pointer.x, pointerInput_.pointer.y);
    const int hoveredAxis = hitGizmo(paths, pivot, gizmoOperation_, mouse, 10.f * uiScale);
    if (hoveredAxis < 0) return false;
    if (activeGizmoAxis_ >= 0 || !pointerInput_.leftPressed) return true;

    gizmoDragStartMouse_ = glm::vec2(mouse.x, mouse.y) - glm::vec2(image.origin);
    dragPivot_ = gizmoPivot_;
    const bool uniform = hoveredAxis == kUniformScaleHandle;
    gizmoAxisWorld_ = uniform ? glm::vec3(0.f) : (*axes)[hoveredAxis];
    if (gizmoOperation_ == GizmoOperation::Rotate) {
        gizmoRotationPlaneNormal_ = gizmoAxisWorld_;
        glm::vec3 hit;
        if (!intersectMouseRayPlane(view, gizmoDragStartMouse_, glm::vec2(image.size),
            dragPivot_, gizmoRotationPlaneNormal_, hit)) return false;
        const auto start = hit - dragPivot_;
        if (glm::dot(start, start) < 1.e-8f) return false;
        gizmoRotationStartVector_ = glm::normalize(start);
    } else {
        glm::vec2 direction(.707f, -.707f);
        if (!uniform) {
            const auto end = paths[hoveredAxis].points[1];
            direction = glm::vec2(end.x - pivot.x, end.y - pivot.y);
        }
        const float length = glm::length(direction);
        gizmoDragAxisScreen_ = length > 1.e-4f ? direction / length : glm::vec2(1.f, 0.f);
        gizmoWorldPerPixel_ = !uniform && length > 1.e-4f ? axisLength / length : 0.f;
    }
    transformRejected_ = !input->transforms().beginPlacement(selection_.items());
    if (!transformRejected_) activeGizmoAxis_ = hoveredAxis;
    return true;
}

void EditorUI::selectNode(const Scene& scene, std::uint64_t id, bool materialFirst) {
    const auto* node = scene.findNode(id);
    if (selection_.sceneId() && selection_.sceneId() != scene.getInstanceId()) {
        auto* dialog = ImGuiFileDialog::Instance();
        if (dialog->IsOpened()) dialog->Close();
        openModelDialog_ = false;
        inspector_ = {};
        assetDrag_.reset();
        objectTargets_.clear();
        revealParents_.clear();
        dropMessage_ = nullptr;
        materialSlotRect_ = {};
        search_[0] = 0;
    }
    SelectionItem item{node ? id : 0};
    // 新建、复制或拖入的模型始终选中实例根，只有显式查看材质时才定位根上的单槽。
    if (node && !node->getLight() && (materialFirst || !node->isModelInstanceRoot()) && node->getMeshes().size() == 1)
        item.slot = node->getMeshes().front()->slotId();
    selection_.choose(scene, item);
    transformRejected_ = false;
    box_.reset();
    focusRequested_ = false;
    face_.index.reset();
    activeGizmoAxis_ = -1;
    materialFirst_ = materialFirst;
    locatedSlot_ = {};
}

void EditorUI::setFacePicking(bool enabled) {
    facePicking_ = enabled;
    if (!enabled) {
        face_ = {};
        lockedFace_ = {};
        box_.reset();
    }
}

void EditorUI::FaceSelection::validate(Scene& scene, Mesh* mesh) {
    if (index && (!mesh || target.resolve(scene) != mesh || lod != mesh->lod || range != mesh->range)) index.reset();
}

void EditorUI::choose(Scene& scene, SelectionItem item, SelectionScope scope) {
    transformRejected_ = false;
    selection_.choose(scene, item, pointerInput_.ctrl, pointerInput_.shift, scope);
    face_ = selection_.locked().node && selection_.locked() == selection_.primary() ? lockedFace_ : FaceSelection{};
}

void EditorUI::clearSelection() {
    selection_.clear();
    face_ = {};
    focusRequested_ = false;
    transformRejected_ = false;
    locatedSlot_ = {};
    materialFirst_ = false;
}

bool EditorUI::applyFocus(Scene& scene, Camera& camera, const WorkspaceLayout& layout) {
    if (!focusRequested_) return false;
    focusRequested_ = false;
    if (layout.pixels.size.y <= 0) return false;
    scene.updateWorldTransforms();
    return selection_.focus(scene, camera, float(layout.pixels.size.x) / layout.pixels.size.y);
}

bool EditorUI::dragging(ProjectDocument& document) const {
    return assetDrag_ || box_ || activeGizmoAxis_ >= 0 || document.previewing();
}

bool EditorUI::workspaceActions(Workspace& workspace, const ViewerWindowStatus& window, const WorkbenchActions& actions,
    bool frozenGraph) {
    const bool compact = workspace.layout(window).needsTemporaryPanels();
    if (!compact) workspace.temporaryOpen = false;
    // 宽窗中的冻结快照随缩放移入临时层。只在越过布局阈值时打开，允许随后按 Escape 关闭。
    if (frozenGraph && compact && !previousCompact_) showPanel(workspace, WorkspacePanel::Graph, true);
    previousCompact_ = compact;
    if (actions.command == WorkbenchKey::Maximize) workspace.toggleMaximized();
    if (actions.command == WorkbenchKey::Escape) {
        if (workspace.dismissLayer()) return false;
        if (!selectedNodeId()) return !actions.input.panelKeyboard;
        clearSelection();
    }
    return false;
}

void EditorUI::interact(Scene& scene, ProjectDocument& document, const PresentedViewport* previous,
    const WorkbenchActions& actions) {
    selection_.sync(scene);
    pointerInput_ = actions.input;
    editKey_ = actions.command;
    if (!pointerInput_.leftDown) cancelInspectorDrag_ = false;
    // 镜头畸变会封锁拾取，但面板仍须允许把畸变调回零。按效果手势自身的输入确定终态。
    if (!pointerInput_.leftDown && !pointerInput_.text) cancelEffectDrag_ = false;
    if (document.effects().active()) {
        const bool interrupted = pointerInput_.popup && (!effectPopup_ || effectPopup_ != effectPopup(false));
        const bool cancel = interrupted || !pointerInput_.focused || pointerInput_.key == WorkbenchKey::Escape ||
            !previous || previous->layout.presentation || previous->content != EditorDisplayContent::Scene;
        if (cancel || (!pointerInput_.leftDown && !pointerInput_.text)) {
            document.effects().finish(!cancel);
            effectPopup_ = 0;
            cancelEffectDrag_ = cancel;
        }
        return;
    }
    const bool validView = previous && !previous->layout.presentation &&
        previous->content == EditorDisplayContent::Scene && !previous->remapped;
    inspector_.settlePreview(document.materialPreview(), pointerInput_, validView);
    const bool blocked = actions.cancel || !validView;
    if (pointerInput_.leftPressed) {
        ignoreAssetClick_ = false;
        dropMessage_ = nullptr;
    }
    if (assetDrag_) {
        updateAssetDrag(scene, document, previous, blocked);
        return;
    }
    if (box_ && box_->view.scene != scene.getInstanceId()) box_.reset();
    if (blocked) {
        if (box_) {
            // 未跨过阈值的按下已经完成点选，松开与缩放窗口同帧不能撤回这次点击。
            if (box_->moved || pointerInput_.popup || !pointerInput_.focused || pointerInput_.key == WorkbenchKey::Escape) {
                selection_ = std::move(box_->before);
                selection_.sync(scene);
                lockedFace_ = box_->lockedFace;
                face_ = box_->face;
                face_.validate(scene, selection_.primary().mesh(scene));
            }
            box_.reset();
        }
        if (document.transforms().active()) document.transforms().finish(false);
        if (document.lighting().previewing()) document.lighting().finishPreview(false);
        if (document.playbackPreview().active()) document.playbackPreview().finish(false);
        cancelInspectorDrag_ = pointerInput_.leftDown || !pointerInput_.focused;
        activeGizmoAxis_ = -1;
        return;
    }
    if (cancelInspectorDrag_) return;
    if (activeGizmoAxis_ >= 0) {
        // 即使主选消失或移出了图像，原手势也必须在这里得到唯一终态。
        auto& transforms = document.transforms();
        const auto& image = previous->layout.image;
        transformRejected_ = !applyGizmoDelta(transforms, previous->camera, glm::vec2(image.size),
            pointerInput_.pointer - glm::vec2(image.origin));
        if (transformRejected_ || !pointerInput_.leftDown) {
            activeGizmoAxis_ = -1;
            if (transforms.active() && !transforms.finish(!transformRejected_)) transformRejected_ = true;
        }
        return;
    }
    if (!pointerInput_.leftDown) {
        if (document.lighting().previewing()) document.lighting().finishPreview(true);
        if (document.playbackPreview().active()) document.playbackPreview().finish(true);
        if (document.transforms().active()) transformRejected_ = !document.transforms().finish(true);
    }
    switch (actions.command) {
    case WorkbenchKey::Focus: focusRequested_ = true; break;
    case WorkbenchKey::Select: gizmoOperation_ = GizmoOperation::Select; break;
    case WorkbenchKey::Translate: gizmoOperation_ = GizmoOperation::Translate; break;
    case WorkbenchKey::Rotate: gizmoOperation_ = GizmoOperation::Rotate; break;
    case WorkbenchKey::Scale: gizmoOperation_ = GizmoOperation::Scale; break;
    default: break;
    }
    const auto mouse = pointerInput_.pointer;
    // 以按下时的修饰键决定目标粒度，框选途中松开 Alt 也不切换模式。
    const auto& press = box_ ? box_->press : pointerInput_;
    const auto scope = facePicking_ || press.alt ? SelectionScope::Exact : SelectionScope::Object;
    if (box_) {
        box_->moved |= glm::distance(mouse, press.pointer) >= 4.f * previous->layout.uiScale;
        if (!pointerInput_.leftDown) {
            if (box_->moved) {
                selection_ = std::move(box_->before);
                selection_.box(scene, box_->view, press.pointer, mouse, press.ctrl, press.shift, scope);
                // 起点命中的面仅用于即时反馈。框选以拖动前的锁定范围为准。
                lockedFace_ = box_->lockedFace;
                face_ = selection_.locked().node && selection_.locked() == selection_.primary()
                    ? lockedFace_ : FaceSelection{};
            }
            box_.reset();
        }
        return;
    }
    if (!actions.beginScene) return;
    const auto& image = previous->layout.image;
    if (gizmoOperation_ != GizmoOperation::Select) {
        auto* selected = scene.findNode(selectedNodeId());
        // 命中只需要主选坐标轴。选框包围盒由实际绘制时计算。
        if (scene.isVisibleInHierarchy(selected) &&
            transformGizmo(scene, {}, previous->camera, image, previous->layout.uiScale, &document)) return;
    }

    // 按下即反馈点选。超过阈值改为框选，取消或叠加选择时使用按下前的集合。
    if (gizmoOperation_ == GizmoOperation::Select && pointerInput_.leftDown)
        box_ = BoxDrag{selection_, face_, lockedFace_, *previous, pointerInput_};
    if (const auto id = lightIcons(scene, previous->camera, image, previous->layout.uiScale, false, mouse)) {
        choose(scene, {id}, scope);
        return;
    }
    // screenRay 接受连续坐标，不先量化到像素中心，也不使用 TAAU 内部目标尺寸。
    const auto hit = scene.pickViewport(previous->camera, mouse - glm::vec2(image.origin), glm::vec2(image.size));
    if (!hit) {
        if (!pointerInput_.ctrl && !pointerInput_.shift) clearSelection();
        return;
    }
    auto* object = scene.findNode(hit->node);
    // 外观只负责显示。点击灯体优先选灯，编辑外观可在层级中显式展开网格槽。
    if (object && object->getLight()) {
        choose(scene, {hit->node}, scope);
        return;
    }
    choose(scene, {hit->node, hit->slot}, scope);
    if (!facePicking_ || selectedNodeId() != hit->node || selection_.primary().slot != hit->slot) return;
    auto* target = object ? object->findMesh(hit->slot) : nullptr;
    if (target && hit->hasFace) {
        face_.index = hit->face;
        face_.target = MeshTarget::capture(scene, *object, *target);
        face_.range = target->range;
        face_.lod = target->lod;
        if (selection_.locked() == selection_.primary()) lockedFace_ = face_;
    }
}

// 只在一次 draw 期间借用宿主对象。面板共用当前选择，跨帧仅保留稳定 ID。
struct EditorUI::PanelContext {
    Renderer& renderer;
    Scene& scene;
    AssetManager& assets;
    const RenderedFrame& frame;
    const EditorPresentation& presentation;
    RenderFrameOptions& options;
    ModelImportAction& model;
    ProjectDocument& document;
    MaterialTextures& textures;
    const MaterialTextureAction& texture;
    EditorWindowControls* windowControls;
    ProjectInteraction* project;
    Workspace* workspace;

    void submit(ProjectActionKind kind, std::string value = {}) {
        if (project && !project->action) project->action = ProjectAction{kind, project->generation, std::move(value)};
    }
};

namespace {
bool toolButton(const char* label, bool active) {
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_Header));
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark));
    }
    const bool clicked = ImGui::Button(label);
    if (active) ImGui::PopStyleColor(2);
    return clicked;
}

void beginPanel(const char* name, WorkspaceRect rect, bool scroll = false) {
    // 固定栏按控件高度居中，滚动内容保留面板内边距。
    if (!scroll) {
        const float gap = (std::max)(0.f, std::floor((rect.size.y - ImGui::GetFrameHeight()) * .5f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {ImGui::GetStyle().WindowPadding.x, gap});
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetStyleColorVec4(ImGuiCol_ChildBg));
    }
    ImGui::SetNextWindowPos({float(rect.origin.x), float(rect.origin.y)});
    ImGui::SetNextWindowSize({float(rect.size.x), float(rect.size.y)});
    ImGui::Begin(name, nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoBringToFrontOnFocus | (scroll ? 0 : ImGuiWindowFlags_NoScrollbar));
    if (!scroll) {
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }
}

void drawFrameProfile(EditorWindowControls& controls, RenderFrameOptions& options) {
    controls.sampleProfiler = true;
    auto& profiler = *controls.profiler;
    const bool zh = chineseUi();
    const char* action = profiler.frozen() ? (zh ? "恢复" : "Resume") : (zh ? "冻结" : "Freeze");
    if (ImGui::SmallButton(action)) profiler.toggleFreeze();
    ImGui::SameLine();
    if (ImGui::SmallButton(zh ? "重置" : "Reset")) controls.resetProfiler = true;
    const auto& p = profiler.display();
    const auto& cpu = p.cpu;
    if (!cpu.frame) {
        ImGui::TextDisabled(uiText("Sampling FPS"));
        return;
    }
    const auto number = [](std::uint64_t n) { return static_cast<unsigned long long>(n); };
    ImGui::TextWrapped(zh ? "宿主 #%llu  %s  %ux" : "Host #%llu  %s  %ux",
        number(cpu.frame), upscalerModeText(cpu.upscaler), cpu.samples);
    ImGui::TextWrapped(uiText("Scene %d x %d  |  Display %d x %d"), cpu.scene.x, cpu.scene.y, cpu.display.x, cpu.display.y);
    if (p.count) {
        const auto ms = p.percentiles();
        ImGui::TextWrapped(zh ? "%.1f FPS · 最近 %d 个呈现间隔" : "%.1f FPS · last %d presents", p.fps(), p.count);
        ImGui::PlotLines("##present", p.intervals.data(), p.count, p.next % p.count, nullptr, 0.f, FLT_MAX, {-1, 50});
        ImGui::TextWrapped("P50 %.2f  P95 %.2f  P99 %.2f ms", ms[0], ms[1], ms[2]);
    }
    ImGui::Separator();
    ImGui::TextWrapped(zh ? "CPU 墙钟 (ms)  更新 %.2f  编辑器 %.2f" : "CPU wall (ms)  Update %.2f  Editor %.2f",
        cpu.update, cpu.editor);
    ImGui::TextWrapped(zh ? "渲染 %.2f (含提取 %.2f)  屏幕 %.2f" : "Render %.2f (incl. extract %.2f)  Screen %.2f",
        cpu.render, cpu.extraction, cpu.screen);
    ImGui::TextWrapped(zh ? "交换含等待 %.2f  上帧限帧 %.2f" : "Swap incl. wait %.2f  Prior limiter %.2f", cpu.swap, cpu.limit);
    if (!cpu.detailed) {
        ImGui::TextDisabled(zh ? "等待详细采样" : "Waiting for detail");
        return;
    }
    const auto& d = cpu.draws;
    ImGui::BeginDisabled(profiler.frozen());
    ImGui::Checkbox(zh ? "GPU 实例化" : "GPU instancing", &options.enableInstancing);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::SmallButton(zh ? "记录对照帧" : "Mark frame")) profiler.markReference();
    ImGui::BeginDisabled(profiler.frozen());
    ImGui::SliderFloat(zh ? "LOD 误差 (像素)" : "LOD error (px)", &options.lodErrorPixels, 0.f, 12.f, "%.1f");
    ImGui::EndDisabled();
    ImGui::TextWrapped(zh ? "已简化 %u / %u 项 · 设为 0 保留原级别" :
        "Simplified %u / %u items · 0 keeps original", cpu.simplifiedItems, cpu.lodCandidates);
    ImGui::TextWrapped(zh ? "采样帧请求%s · 实例批次 %llu · 覆盖 %llu 项" :
        "Request %s · %llu batches · %llu items",
        cpu.instancingRequested ? (zh ? "开启" : "on") : (zh ? "关闭" : "off"),
        number(cpu.instancedDraws), number(cpu.batchedItems));
    if (const auto& ref = profiler.reference()) {
        ImGui::TextWrapped(zh ? "对照 #%llu · %d×%d · 绘制 %llu · 渲染 %.2f ms" :
            "Ref #%llu · %dx%d · %llu draws · render %.2f ms",
            number(ref->frame), ref->scene.x, ref->scene.y, number(ref->draws.calls), ref->render);
        ImGui::TextDisabled(zh ? "固定机位、画质与尺寸后比较" : "Match camera, quality and size");
    }
    ImGui::TextWrapped(zh ? "绘制 %llu (含间接 %llu)" : "Draws %llu (incl. indirect %llu)", number(d.calls), number(d.indirect));
    ImGui::TextWrapped(zh ? "直接绘制 · 实例 %llu  顶点 %llu  索引 %llu  三角形 %llu" :
        "Direct · Instances %llu  Vertices %llu  Indices %llu  Triangles %llu",
        number(d.instances), number(d.vertices), number(d.indices), number(d.triangles));
    ImGui::TextWrapped(zh ? "程序切换 %llu  目标切换 %llu" : "Program changes %llu  Target changes %llu",
        number(d.programChanges), number(d.targetChanges));
    ImGui::Separator();
    const auto& gpu = p.gpu;
    if (!p.gpuAvailable) ImGui::TextDisabled(zh ? "GPU 计时不可用" : "GPU timing unavailable");
    else {
        ImGui::TextWrapped(zh ? "GPU 整图丢弃 %llu" : "Dropped graphs %llu", number(p.discarded));
        if (!gpu.milliseconds) ImGui::TextDisabled(zh ? "等待 GPU 样本" : "GPU pending");
        else {
            ImGui::TextWrapped(zh ? "GPU #%llu  %.2f ms  延迟 %llu 帧" : "GPU #%llu  %.2f ms  age %llu",
                number(gpu.hostFrame), *gpu.milliseconds, number(cpu.frame - gpu.hostFrame));
            if (ImGui::CollapsingHeader(zh ? "阶段耗时 (ms)" : "Pass times (ms)", ImGuiTreeNodeFlags_DefaultOpen)) {
                for (const auto& pass : gpu.passes) {
                    if (pass.milliseconds) ImGui::TextWrapped("[%zu] %.3f  %s", pass.index, *pass.milliseconds, pass.name.c_str());
                    else ImGui::TextWrapped("[%zu] --  %s", pass.index, pass.name.c_str());
                }
            }
        }
    }
    ImGui::Separator();
}

void drawMemory(EditorWindowControls& controls, const AssetManager& assets) {
    controls.sampleMemory = true;
    const auto& memory = *controls.memory;
    const auto& s = memory.sample;
    const bool zh = chineseUi();
    if (!s.frame) {
        ImGui::TextDisabled(zh ? "等待采样" : "Waiting for sample");
        return;
    }

    if (ImGui::SmallButton(zh ? "设为基准" : "Set baseline")) controls.setMemoryBaseline = true;
    ImGui::SameLine();
    ImGui::Text("#%llu", static_cast<unsigned long long>(s.frame));
    const auto& base = memory.baseline ? *memory.baseline : s;
    if (const auto* queue = assets.modelRequests()) {
        const auto& frame = queue->lastFrame();
        const auto& limit = queue->limits();
        constexpr double mib = 1024. * 1024.;
        ImGui::TextWrapped(zh ? "模型队列 %zu · 已解码 %.1f / %.0f MiB · 峰值 %.1f" :
            "Queue %zu · decoded %.1f / %.0f MiB · peak %.1f",
            frame.queueDepth, frame.payloadBytes / mib, limit.decoded / mib, frame.peakPayloadBytes / mib);
        ImGui::TextWrapped(zh ? "暂存 %.1f / %.0f MiB · 单帧上传峰值 %.1f MiB" :
            "Staging %.1f / %.0f MiB · peak upload/frame %.1f MiB",
            frame.inFlightBytes / mib, limit.staging / mib, frame.peakFrameBytes / mib);
        ImGui::TextWrapped(zh ? "上次交付后缓存 %.1f / %.0f MiB · 已回收 %.1f MiB" :
            "Cache at delivery %.1f / %.0f MiB · reclaimed %.1f MiB",
            frame.cacheBytes / mib, limit.cache / mib, frame.reclaimedBytes / mib);
        ImGui::TextWrapped(zh ? "解码拒绝 %zu · 单笔超帧预算 %zu" :
            "Decode rejections %zu · oversized uploads %zu", frame.payloadRejections, frame.oversizedTotal);
    }
    if (memory.baseline) {
        ImGui::SameLine();
        ImGui::Text(zh ? "基准 #%llu" : "Base #%llu", static_cast<unsigned long long>(base.frame));
    }
    if (ImGui::BeginTable("##memory", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn(zh ? "统计范围" : "Scope", ImGuiTableColumnFlags_WidthStretch, 1.6f);
        ImGui::TableSetupColumn(zh ? "当前" : "Now", ImGuiTableColumnFlags_WidthStretch, 1.f);
        ImGui::TableSetupColumn(zh ? "差值" : "Delta", ImGuiTableColumnFlags_WidthStretch, 1.f);
        ImGui::TableHeadersRow();
        const auto printBytes = [](double bytes, bool sign) {
            const bool mib = std::abs(bytes) >= 1048576.;
            const bool kib = !mib && std::abs(bytes) >= 1024.;
            ImGui::Text(sign ? "%+.2f %s" : "%.2f %s", bytes / (mib ? 1048576. : kib ? 1024. : 1.),
                mib ? "MiB" : kib ? "KiB" : "B");
        };
        const auto row = [&](const char* label, std::size_t value, std::size_t prior, bool compare = true) {
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", label);
            ImGui::TableNextColumn();
            printBytes(double(value), false);
            ImGui::TableNextColumn();
            if (memory.baseline && compare) printBytes(double(value) - double(prior), true);
            else ImGui::TextDisabled("--");
        };
        if (s.process) {
            row(zh ? "进程工作集" : "Working set", s.process->workingSet,
                base.process ? base.process->workingSet : 0, bool(base.process));
            row(zh ? "私有提交" : "Private commit", s.process->privateCommit,
                base.process ? base.process->privateCommit : 0, bool(base.process));
        }
        const auto& a = s.assets;
        const auto& b = base.assets;
        row(zh ? "项目 CPU 估算" : "Project CPU", a.total(), b.total());
        row(zh ? "几何" : "Geometry", a.geometry, b.geometry);
        row("BVH", a.bvh, b.bvh);
        row(zh ? "关节与形变" : "Skin / morph", a.deformation, b.deformation);
        row(zh ? "动画轨" : "Tracks", a.animation, b.animation);
        row(zh ? "编码图像" : "Encoded", a.encoded, b.encoded);
        row(zh ? "解码图像" : "Decoded", a.decoded, b.decoded);
        row(zh ? "另列上传暂存" : "Staging (extra)", a.staging, b.staging);
        row(zh ? "GL 逻辑估算" : "GL logical", s.device.current, base.device.current);
        const auto device = [&](const char* label, StorageClass kind) {
            row(label, s.device.get(kind), base.device.get(kind));
        };
        device(zh ? "二维纹理" : "2D", StorageClass::Texture2D);
        device(zh ? "立方图" : "Cube", StorageClass::Cube);
        device(zh ? "三维纹理" : "3D", StorageClass::Volume);
        device(zh ? "多采样" : "MSAA", StorageClass::Multisample);
        device(zh ? "顶点缓冲" : "Vertex", StorageClass::Vertex);
        device(zh ? "索引缓冲" : "Index", StorageClass::Index);
        device(zh ? "通用缓冲" : "Buffers", StorageClass::Buffer);
        device(zh ? "参数缓冲" : "Uniform", StorageClass::Uniform);
        const auto& r = s.renderer;
        const auto& old = base.renderer;
        row(zh ? "其中场景附件" : "Incl. scene", r.scene, old.scene);
        row(zh ? "其中阴影" : "Incl. shadows", r.shadows, old.shadows);
        row(zh ? "其中场景历史" : "Incl. history", r.sceneHistory, old.sceneHistory);
        row(zh ? "其中体积雾" : "Incl. fog", s.fogImages, base.fogImages);
        row(zh ? "其中图池借出" : "Incl. pool active", r.poolInUse, old.poolInUse);
        row(zh ? "其中图池空闲" : "Incl. pool idle", r.poolIdle, old.poolIdle);
        ImGui::EndTable();
    }
    if (!s.process) ImGui::TextDisabled(zh ? "进程读数不可用" : "Process counters unavailable");
    ImGui::TextWrapped(zh ? "GL 逻辑峰值 %.2f MiB，实际显存未知。各口径不能相加。" :
        "GL logical peak %.2f MiB. Driver residency unknown. Do not sum scopes.", s.device.peak / 1048576.);
    ImGui::TextWrapped(zh ? "模型 %zu，网格 %zu。仅计缓存、场景和已移交的有效数组。未计后台作业 %zu 个。" :
        "%zu models, %zu meshes. Payloads from cache, scene and published work. %zu unfinished jobs excluded.",
        s.assets.models, s.assets.meshes, s.assets.pendingWorkers);
}

void drawProfiler(Renderer& renderer, AssetManager& assetManager, EditorWindowControls* controls,
    bool& memoryPage, RenderFrameOptions& options) {
    if (controls && controls->memory) {
        const bool zh = chineseUi();
        if (ImGui::RadioButton(zh ? "性能" : "Performance", !memoryPage)) memoryPage = false;
        ImGui::SameLine();
        if (ImGui::RadioButton(zh ? "内存" : "Memory", memoryPage)) memoryPage = true;
        if (memoryPage) {
            drawMemory(*controls, assetManager);
            return;
        }
    }
    if (controls && controls->profiler) {
        drawFrameProfile(*controls, options);
        if (controls->profiler->frozen()) return;
    }
    if (ImGui::CollapsingHeader(uiText("Render Statistics"), ImGuiTreeNodeFlags_DefaultOpen)) {
        const RenderStats& stats = renderer.getRenderStats();
        ImGui::Text(uiText("Submitted: %u"), stats.submittedItems);
        ImGui::Text(uiText("Visible: %u"), stats.visibleItems);
        for (const auto& issue : stats.missingUVs) ImGui::TextWrapped(uiText("Missing UV  %s"), issue.c_str());
        ImGui::Text(uiText("Culled: %u"), stats.culledItems);
        ImGui::Text(uiText("Invalid Bounds: %u"), stats.invalidBoundsItems);
        ImGui::Text(uiText("Shadow / Opaque / Transparent: %u / %u / %u"),
            stats.shadowItems, stats.opaqueItems, stats.transparentItems);
        ImGui::Text(uiText("Visible Triangles: %llu"), static_cast<unsigned long long>(stats.visibleTriangles));
    }
    if (ImGui::CollapsingHeader(uiText("Shader System"))) {
        const ShaderLibraryStats stats = assetManager.getShaderLibrary().getStats();
        ImGui::Text(uiText("Techniques: %llu"), static_cast<unsigned long long>(stats.techniqueCount));
        ImGui::Text(uiText("Programs / Variants: %llu / %llu"),
            static_cast<unsigned long long>(stats.programCount),
            static_cast<unsigned long long>(stats.variantCount));
        ImGui::Text(uiText("Reload Success / Failed: %llu / %llu"),
            static_cast<unsigned long long>(stats.successfulReloads),
            static_cast<unsigned long long>(stats.failedReloads));
        if (ImGui::Button(uiText("Reload Shaders"))) assetManager.getShaderLibrary().requestReload();
    }
}

void drawGraphSnapshot(ViewerGraph& panel) {
    const auto& graph = panel.snapshot;
    if (!graph.frame) {
        ImGui::TextWrapped("%s", panel.status.empty() ? "等待下一帧" : panel.status.c_str());
        return;
    }
    if (ImGui::SmallButton(panel.frozen ? "恢复快照" : "冻结快照")) panel.frozen = !panel.frozen;
    ImGui::SameLine();
    if (ImGui::SmallButton("导出快照")) panel.exportRequested = true;
    ImGui::BeginDisabled(panel.frozen);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##graphImage", graphImages[panel.requested].name)) {
        for (std::size_t i = 0; i < std::size(graphImages); ++i) {
            if (ImGui::Selectable(graphImages[i].name, panel.requested == i)) panel.requested = i;
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    ImGui::TextWrapped("帧 #%llu  视图 %llu/%llu  %s  %dx%d", static_cast<unsigned long long>(graph.frame),
        static_cast<unsigned long long>(graph.view.slot), static_cast<unsigned long long>(graph.view.generation),
        graphImages[panel.captured].name, panel.image.x, panel.image.y);
    ImGui::TextWrapped("场景 %dx%d · 显示 %dx%d", panel.scene.x, panel.scene.y, panel.display.x, panel.display.y);
    if (panel.writer) ImGui::Text("P%zu -> R%zu", *panel.writer, *panel.resource);
    if (!panel.exportStatus.empty()) ImGui::TextWrapped("上次导出 %s", panel.exportStatus.c_str());
    if (panel.captured != panel.requested) ImGui::TextDisabled("切换中");
    if (!panel.status.empty()) ImGui::TextWrapped("%s", panel.status.c_str());
    if (!graph.error.empty()) ImGui::TextWrapped("%s", graph.error.c_str());
    if (graph.milliseconds) ImGui::Text("GPU %.3f ms", *graph.milliseconds);
    else ImGui::TextDisabled(panel.timingAvailable ? "等待 GPU 或本帧无样本" : "GPU 计时不可用");

    // 同名阶段的登记编号与输出共同标识选择，避免缩减 Bloom 层数后误指向另一个阶段。
    const auto passKey = [&](std::size_t i) {
        const auto& pass = graph.passes[i];
        auto text = "P" + std::to_string(i) + " " + pass.name;
        for (const auto& use : pass.uses)
            if (use.access != RenderGraphAccess::Read) text += " / " + graph.resources[use.resource].name;
        return text;
    };
    const auto resourceKey = [&](std::size_t i) { return "R" + std::to_string(i) + " " + graph.resources[i].name; };
    const auto select = [](const char* id, std::size_t count, std::string& key, const auto& label, std::size_t initial) {
        if (key.empty() && initial < count) key = label(initial);
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo(id, key.c_str())) {
            for (std::size_t i = 0; i < count; ++i) {
                const auto item = label(i);
                ImGui::PushID(int(i));
                if (ImGui::Selectable(item.c_str(), item == key)) key = item;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        for (std::size_t i = 0; i < count; ++i) if (label(i) == key) return i;
        ImGui::TextDisabled(count ? "选择已失效，请重新选择" : "无记录");
        return count;
    };
    if (panel.writer && ImGui::SmallButton("定位画面来源")) {
        panel.passSelection = passKey(*panel.writer);
        panel.resourceSelection = resourceKey(*panel.resource);
    }
    ImGui::TextDisabled("阶段 · 登记编号 / 写入目标");
    const auto p = select("##graphPass", graph.passes.size(), panel.passSelection, passKey, panel.writer.value_or(0));
    if (p < graph.passes.size()) {
        const auto& pass = graph.passes[p];
        const auto order = pass.order ? std::to_string(*pass.order) : "--";
        ImGui::TextWrapped("调度 %s · %s · %s", order.c_str(), pass.executed ? "已调用" : "未调用", pass.result.c_str());
        if (pass.milliseconds) ImGui::Text("%.3f ms", *pass.milliseconds);
        else ImGui::TextDisabled("耗时 --");
        std::string parents;
        for (auto dep : pass.dependencies) parents += " P" + std::to_string(dep);
        ImGui::TextWrapped("编译依赖%s", parents.empty() ? " 无" : parents.c_str());
        for (const auto& use : pass.uses) {
            ImGui::TextWrapped("%s  %s", graph.resources[use.resource].name.c_str(), graphUseText(use).c_str());
        }
    }
    ImGui::TextDisabled("资源 · 登记编号 / 名称");
    const auto r = select("##graphResource", graph.resources.size(), panel.resourceSelection,
        resourceKey, panel.resource.value_or(0));
    if (r < graph.resources.size()) {
        const auto& resource = graph.resources[r];
        ImGui::TextWrapped("%s  %s", resource.transient ? "临时" : "导入", graphResourceText(resource).c_str());
        if (resource.first) ImGui::Text("调度首末 %zu - %zu", *resource.first, *resource.last);
        else ImGui::TextDisabled("未调度");
        for (std::size_t i = 0; i < graph.passes.size(); ++i) {
            for (const auto& use : graph.passes[i].uses) {
                if (use.resource == r)
                    ImGui::TextWrapped("P%zu %s  %s", i, graph.passes[i].result.c_str(), graphUseText(use).c_str());
            }
        }
    }
}

void drawGraph(Renderer& renderer, EditorWindowControls* controls) {
    if (controls && controls->graph) {
        controls->inspectGraph = controls->graph->visible;
        ImGui::Checkbox("启用帧图快照", &controls->inspectGraph);
        if (controls->inspectGraph) {
            drawGraphSnapshot(*controls->graph);
            return;
        }
    }
    const RenderGraph::Stats& stats = renderer.getLastRenderGraphStats();
    ImGui::Text(uiText("Passes: %llu"), static_cast<unsigned long long>(stats.passCount));
    ImGui::Text(uiText("Skipped / Failed: %llu / %llu"),
        static_cast<unsigned long long>(stats.skippedPassCount),
        static_cast<unsigned long long>(stats.failedPassCount));
    ImGui::Text(uiText("Resources (Imported / Transient): %llu (%llu / %llu)"),
        static_cast<unsigned long long>(stats.resourceCount),
        static_cast<unsigned long long>(stats.importedResourceCount),
        static_cast<unsigned long long>(stats.transientResourceCount));
    const RenderTargetPool::Stats& poolStats = renderer.getRenderTargetPoolStats();
    ImGui::Text(uiText("Transient Pool: %llu targets, %llu in use, reuse %llu / acquire %llu"),
        static_cast<unsigned long long>(poolStats.totalTargets),
        static_cast<unsigned long long>(poolStats.inUseTargets),
        static_cast<unsigned long long>(poolStats.reuseCount),
        static_cast<unsigned long long>(poolStats.acquireCount));
    constexpr double bytesPerMiB = 1024.0 * 1024.0;
    ImGui::Text(uiText("Estimated pool attachments (MiB)"));
    ImGui::Text(uiText("In use %.2f  |  Peak in use %.2f  |  Allocated %.2f"),
        poolStats.estimatedInUseBytes / bytesPerMiB, poolStats.peakEstimatedInUseBytes / bytesPerMiB,
        poolStats.estimatedBytes / bytesPerMiB);
}

}

void EditorUI::drawConsole() {
    const auto& path = Logger::GetLogFilePath();
    ImGui::TextWrapped("%s", path.c_str());
    // 只在页签可见时取末尾 16 KiB，跳过被截断的首行。
    if (ImGui::GetTime() >= nextLogRefresh_) {
        nextLogRefresh_ = ImGui::GetTime() + .5;
        std::ifstream log(std::filesystem::u8path(path), std::ios::binary | std::ios::ate);
        if (!log) consoleTail_ = uiText("Cannot read log");
        else {
            const auto start = (std::max)(std::streamoff(0), std::streamoff(log.tellg()) - 16384);
            log.seekg(start);
            if (start) log.ignore(16384, '\n');
            consoleTail_.assign(std::istreambuf_iterator<char>(log), {});
        }
    }
    ImGui::TextUnformatted(consoleTail_.c_str());
}

void EditorUI::showPanel(Workspace& workspace, WorkspacePanel panel, bool temporary) {
    if (!temporary) {
        workspace.activate(panel);
        return;
    }
    // 临时查看不改写宽窗的活动页、隐藏和折叠偏好。
    workspace.maximized = false;
    temporaryPanel_ = panel;
    workspace.temporaryOpen = true;
}

void EditorUI::drawLayoutMenu(Workspace& workspace, bool compact) {
    const char* modes[]{uiText("Edit"), uiText("Debug"), uiText("Present")};
    const char* regions[]{uiText("Left"), uiText("Right"), uiText("Bottom")};
    const bool shortBar = ImGui::GetContentRegionAvail().x < ImGui::GetFontSize() * 24.f;
    if (shortBar && ImGui::Button(uiText("Mode"))) ImGui::OpenPopup("Modes");
    if (!shortBar || ImGui::BeginPopup("Modes")) {
        for (const auto mode : workspaceModes) {
            if (toolButton(modes[static_cast<unsigned>(mode)], mode == workspace.mode())) {
                workspace.switchMode(mode);
                if (shortBar) ImGui::CloseCurrentPopup();
            }
            if (!shortBar) ImGui::SameLine();
        }
        if (shortBar) ImGui::EndPopup();
    }
    if (shortBar) ImGui::SameLine();
    if (ImGui::Button(uiText("Layout"))) ImGui::OpenPopup("Workspace layout");
    if (!ImGui::BeginPopup("Workspace layout")) return;
    if (workspace.recovered()) ImGui::TextUnformatted(uiText("Invalid file. Using default layouts."));
    if (ImGui::MenuItem(uiText("Reset current layout"))) workspace.reset();
    if (!compact) {
        ImGui::Separator();
        for (auto region : dockRegions) {
            const auto& group = workspace.group(region);
            const bool enabled = std::any_of(group.tabs.begin(), group.tabs.end(),
                [&](auto panel) { return !workspace.hidden(panel); });
            if (ImGui::MenuItem(regions[static_cast<unsigned>(region)], nullptr, !group.collapsed, enabled))
                workspace.collapse(region, !group.collapsed);
        }
    }
    ImGui::Separator();
    for (auto panel : workspacePanels) {
        const auto& group = workspace.group(workspace.regionOf(panel));
        if (ImGui::MenuItem(uiText(panelKey(panel)), nullptr, !group.collapsed && !workspace.hidden(panel))) {
            showPanel(workspace, panel, compact);
        }
    }
    ImGui::EndPopup();
}

void EditorUI::drawFiles(PanelContext& ui) {
    auto& assetManager = ui.assets;
    auto& scene = ui.scene;
    auto& document = ui.document;
    auto& modelAction = ui.model;
    auto& textures = ui.textures;
    auto* project = ui.project;
    auto& frameOptions = ui.options;
    // 与选图和模型对话框共用同一选择器。文档操作期间不能保留待发布的异步修改。
    auto* dialog = ImGuiFileDialog::Instance();
    const bool pending = modelAction.busy || modelAction.retry || !modelAction.selectedPath.empty() || textures.busy();
    const auto chooseSaveProject = [&] {
        IGFD::FileDialogConfig config;
        config.path = assetManager.resolvePath(".");
        config.fileName = "scene.renderproj";
        config.flags = ImGuiFileDialogFlags_ConfirmOverwrite | ImGuiFileDialogFlags_Modal;
        dialog->OpenDialog("SaveProject", uiText("Save meshes, materials and model instances"), ".renderproj", config);
    };
    if (project && project->chooseSavePath && !dialog->IsOpened()) chooseSaveProject();
    if (dialog->Display("SaveProject")) {
        if (!pending && dialog->IsOk()) {
            if (project) ui.submit(ProjectActionKind::Save, dialog->GetFilePathName());
            else document.save(dialog->GetFilePathName());
        } else if (project && project->chooseSavePath) {
            ui.submit(ProjectActionKind::Cancel);
        }
        dialog->Close();
    }
    if (dialog->Display("OpenProject")) {
        if (!pending && dialog->IsOk()) {
            if (project) ui.submit(ProjectActionKind::Open, dialog->GetFilePathName());
            else if (document.open(dialog->GetFilePathName())) {
                // 嵌入式宿主会在本帧替换场景节点。后续面板按当前选择重新解析对象。
                selection_.sync(scene);
                frameOptions.resetMotionHistory = true;
            }
        }
        dialog->Close();
    }
    if (project && project->confirmLeave) ImGui::OpenPopup(uiText("Unsaved project"));
    if (project && ImGui::BeginPopupModal(uiText("Unsaved project"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(uiText("Save changes before leaving this project?"));
        if (!project->canSave)
            ImGui::TextDisabled(uiText("Finish pending uploads and edits before saving."));
        ImGui::BeginDisabled(!project->canSave);
        if (ImGui::Button(uiText("Save"))) {
            ui.submit(ProjectActionKind::SaveBeforeLeaving);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(uiText("Discard"))) {
            ui.submit(ProjectActionKind::Discard);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(uiText("Cancel")) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            ui.submit(ProjectActionKind::Cancel);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (openModelDialog_) {
        IGFD::FileDialogConfig config;
        config.path = assetManager.resolvePath("resources/objects");
        config.countSelectionMax = 1;
        ImGuiFileDialog::Instance()->OpenDialog("ChooseModelDlgKey", uiText("Choose Model"), ".obj,.fbx,.glb,.gltf,.dae", config);
        openModelDialog_ = false;
    }
    if (ImGuiFileDialog::Instance()->Display("ChooseModelDlgKey")) {
        if (ImGuiFileDialog::Instance()->IsOk()) modelAction.selectedPath = ImGuiFileDialog::Instance()->GetFilePathName();
        ImGuiFileDialog::Instance()->Close();
    }
    if (textures.choosing() && !dialog->IsOpened()) {
        IGFD::FileDialogConfig config;
        config.path = assetManager.resolvePath("resources/textures");
        config.countSelectionMax = 1;
        dialog->OpenDialog("ChooseTextureDlgKey", uiText("Choose Texture"), ".png,.jpg,.jpeg,.bmp,.tga,.ppm", config);
    }
    if (dialog->Display("ChooseTextureDlgKey")) {
        if (dialog->IsOk()) textures.select(scene, dialog->GetFilePathName());
        else textures.cancel();
        dialog->Close();
    }
    if (project) {
        const bool shortBar = ImGui::GetContentRegionAvail().x < ImGui::GetFontSize() * 42.f;
        const auto active = std::find_if(project->scenes.begin(), project->scenes.end(),
            [&](const auto& choice) { return choice.id == project->sceneId; });
        if (active != project->scenes.end()) {
            const float width = ImGui::GetFontSize() * (shortBar ? 7.f : 13.f);
            const auto label = compactLabel(uiMessage(active->label),
                width - ImGui::GetFrameHeight() - 2.f * ImGui::GetStyle().FramePadding.x);
            ImGui::SetNextItemWidth(width);
            if (ImGui::BeginCombo(shortBar ? "##Scene" : uiText("Scene"), label.c_str())) {
                for (const auto& sceneChoice : project->scenes) {
                    const bool selected = sceneChoice.id == project->sceneId;
                    if (ImGui::Selectable(uiMessage(sceneChoice.label).c_str(), selected) && !selected)
                        ui.submit(ProjectActionKind::SelectScene, std::string(sceneChoice.id));
                    if (ImGui::IsItemHovered() && chineseUi() && !sceneChoice.hint.empty())
                        ImGui::SetTooltip("%s", sceneChoice.hint.data());
                    if (selected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            } else if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", chineseUi() && !active->hint.empty() ? active->hint.data() : uiMessage(active->label).c_str());
            }
        }
        ImGui::SameLine();
        if (ImGui::Button(uiText("File"))) ImGui::OpenPopup("Project files");
        ImGui::SameLine();
        if (ui.workspace) {
            drawLayoutMenu(*ui.workspace, ui.presentation.layout.needsTemporaryPanels());
            ImGui::SameLine();
        }
        const auto fits = [](const char* label) {
            return ImGui::GetContentRegionAvail().x >= ImGui::CalcTextSize(label).x +
                2 * ImGui::GetStyle().FramePadding.x + ImGui::GetStyle().ItemSpacing.x + 2 * ImGui::GetFontSize();
        };
        if (active != project->scenes.end()) {
            auto& cameras = document.cameras();
            ImGui::BeginDisabled(document.previewing() || ui.presentation.content != EditorDisplayContent::Scene);
            for (std::size_t i = 0; i < cameras.views().size() && i < 4; ++i) {
                char title[64];
                std::snprintf(title, sizeof(title), uiText("Camera %zu"), i + 1);
                if (!fits(title)) break;
                if (ImGui::Button(title) && cameras.select(cameras.views()[i].id)) frameOptions.resetMotionHistory = true;
                ImGui::SameLine();
            }
            if (project->subject && scene.findNode(project->subject) && fits(uiText("Inspect subject"))) {
                if (ImGui::Button(uiText("Inspect subject"))) {
                    selectNode(scene, project->subject, true);
                    if (ui.workspace) showPanel(*ui.workspace, WorkspacePanel::Inspector, ui.presentation.layout.needsTemporaryPanels());
                }
                ImGui::SameLine();
            }
            ImGui::EndDisabled();
        }
    }
    if (project && !project->missingUri.empty()) {
        // 给模型相对路径与重试按钮留出可读宽度，长路径仍在窄屏内换行。
        const auto screen = ImGui::GetIO().DisplaySize;
        const auto width = (std::min)(screen.x * .85f, ImGui::GetFontSize() * 30.f);
        ImGui::SetNextWindowSizeConstraints({width, 0.f}, {width, screen.y * .8f});
    }
    if (!project || ImGui::BeginPopup("Project files")) {
        ImGui::BeginDisabled(pending || dialog->IsOpened());
        if (ImGui::Button(uiText("Save project"))) chooseSaveProject();
        ImGui::SameLine();
        if (ImGui::Button(uiText("Open project"))) {
            IGFD::FileDialogConfig config;
            config.path = assetManager.resolvePath(".");
            config.flags = ImGuiFileDialogFlags_Modal;
            dialog->OpenDialog("OpenProject", uiText("Open meshes, materials and model instances"), ".renderproj", config);
        }
        ImGui::EndDisabled();
        ImGui::TextWrapped("%s", uiText("Project saves objects, transforms, visibility, materials, meshes, lights, fog, animation, cameras and effects"));
        if (document.hasUnsavedChanges())
            ImGui::TextUnformatted(uiText("Unsaved project changes"));
        const auto fileStatus = project ? project->status : std::string_view(document.status());
        if (!fileStatus.empty()) ImGui::TextWrapped("%s", uiMessage(fileStatus).c_str());
        if (project && !project->missingUri.empty()) {
            ImGui::TextWrapped("%s", project->missingUri.c_str());
            if (!project->retryPath.empty()) {
                ImGui::TextWrapped("%s", project->retryPath.c_str());
                ImGui::BeginDisabled(pending || dialog->IsOpened() || document.previewing());
                if (ImGui::Button(uiText("Retry opening project"))) ui.submit(ProjectActionKind::Open, project->retryPath);
                ImGui::EndDisabled();
            }
        } else if (!project && document.missingAsset()) {
            ImGui::TextWrapped("%s", document.missingAsset()->uri.c_str());
        }
        if (project) ImGui::EndPopup();
    }
    if (project) {
        const auto title = uiMessage(project->title);
        const auto name = compactLabel(title, ImGui::GetContentRegionAvail().x - ImGui::GetFontSize() * 1.5f);
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%s%s", name.c_str(), document.hasUnsavedChanges() ? " *" : "");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", title.c_str(), uiMessage(project->status).c_str());
    }
}

void EditorUI::notifyObjectChange(const char* message) {
    dropMessage_ = message;
    dropMessageUntil_ = ImGui::GetTime() + 4.;
}

bool EditorUI::canDeleteSelection(const PanelContext& ui) const {
    const auto target = selection_.primary();
    // 精确选中的槽不能隐式升级成整棵模型。带外观的灯只能显式移除组件。
    if (selection_.items().size() != 1 || target.slot) return false;
    if (ui.document.isObjectRoot(target.node)) return true;
    const auto* node = ui.scene.findNode(target.node);
    return node && node->getMeshes().empty() && ui.document.lighting().owns(target.node);
}

void EditorUI::deleteSelection(PanelContext& ui) {
    if (!selectedNodeId() || dragging(ui.document)) return;
    if (!canDeleteSelection(ui)) {
        notifyObjectChange("Select one removable object");
        return;
    }
    const auto id = selectedNodeId();
    auto& lighting = ui.document.lighting();
    const bool removed = lighting.owns(id) ? lighting.remove(id) : ui.document.removeObject(id);
    if (!removed) {
        notifyObjectChange("Object change rejected");
        return;
    }
    clearSelection();
    selection_.sync(ui.scene);
    ui.options.resetMotionHistory = true;
    notifyObjectChange("Object removed");
}

// 在遍历树之前提交命令，避免在展开节点时使当前子数组或检查器引用失效。
void EditorUI::drawObjectMenu(PanelContext& ui) {
    auto& scene = ui.scene;
    auto& document = ui.document;
    ImGui::BeginDisabled(document.previewing());
    if (ImGui::Button(uiText("Objects"), {-1.f, 0.f})) {
        objectScene_ = scene.getInstanceId();
        includeDescendants_ = false;
        objectTargets_ = selection_.items();
        ImGui::OpenPopup("Object menu");
    }
    const float em = ImGui::GetFontSize();
    ImGui::SetNextWindowSizeConstraints({em * 18.f, 0.f}, {em * 28.f, ImGui::GetIO().DisplaySize.y * .7f});
    if (ImGui::BeginPopup("Object menu")) {
        if (objectScene_ != scene.getInstanceId() || selection_.items() != objectTargets_ || document.previewing()) {
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            ImGui::EndDisabled();
            return;
        }
        using Id = SceneNode::Id;
        Id created = 0;
        bool changed = false;
        const bool canMove = !objectTargets_.empty() && std::none_of(objectTargets_.begin(), objectTargets_.end(),
            [&](const auto& item) {
                const auto root = scene.modelPlaybackRootId(item.node);
                return document.lighting().owns(item.node) || (root && root != item.node);
            });
        const auto selected = selectedNodeId();
        const bool single = objectTargets_.size() == 1 && document.isObjectRoot(selected);
        if (ImGui::MenuItem(uiText("New group"))) {
            created = document.createGroup(uiText("Object group"));
            changed = created != 0;
            if (!changed) notifyObjectChange("Object change rejected");
        }
        if (ImGui::BeginMenu(uiText("Add weather"))) {
            const auto item = [&](const char* label, WeatherKind weather) {
                if (!ImGui::MenuItem(uiText(label))) return;
                created = document.createGroup(uiText(label), weather);
                changed = created != 0;
                if (!changed) notifyObjectChange("Object change rejected");
            };
            item("Rain streaks", WeatherKind::Rain);
            item("Snow", WeatherKind::Snow);
            item("Hail", WeatherKind::Hail);
            item("Dense fog", WeatherKind::Fog);
            item("Wind field", WeatherKind::Wind);
            item("Airborne leaves", WeatherKind::Leaves);
            item("Wind trails", WeatherKind::Gusts);
            item("Overcast", WeatherKind::Overcast);
            item("Snow mist", WeatherKind::SnowMist);
            item("Wet ground", WeatherKind::WetGround);
            item("Snow cover", WeatherKind::SnowCover);
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem(uiText("Duplicate object"), nullptr, false, single)) {
            created = document.duplicateObject(selected);
            changed = created != 0;
            if (!changed) notifyObjectChange("Object change rejected");
        }
        const bool removable = canDeleteSelection(ui);
        if (ImGui::MenuItem(uiText("Delete object"), "Delete", false, removable)) deleteSelection(ui);
        if (ImGui::MenuItem(uiText("Clear selection"), "Esc", false, !objectTargets_.empty())) clearSelection();
        if (!removable && !objectTargets_.empty()) ImGui::TextWrapped("%s", uiText("Select one removable object"));
        if (canMove && !changed && selection_.items() == objectTargets_) {
            ImGui::Separator();
            ImGui::TextDisabled("%s", uiText("Change parent"));
            if (ImGui::RadioButton(uiText("Keep world"), keepWorld_)) keepWorld_ = true;
            ImGui::SameLine();
            if (ImGui::RadioButton(uiText("Keep local"), !keepWorld_)) keepWorld_ = false;
            ImGui::Checkbox(uiText("Show nested targets"), &includeDescendants_);
            std::optional<Id> parent;
            if (ImGui::Selectable(uiText("Scene root"))) parent = 0;
            // 同名节点按可见树次序区分。行号只用于显示，按钮和命令始终使用节点身份。
            int line = 0;
            const auto visit = [&](auto&& self, const SceneNode& node, int depth) -> void {
                ++line;
                const auto id = node.getId();
                if (selection_.contains(id) || document.lighting().owns(id)) return;
                const auto prefix = std::string((std::min)(depth, 6) * 2, ' ') + std::to_string(line) + "  ";
                const auto label = compactLabel(prefix + nodeCaption(node), 23.f * em) + "###parent-" + std::to_string(id);
                if (ImGui::Selectable(label.c_str())) parent = id;
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", nodeCaption(node));
                if (includeDescendants_)
                    for (const auto& child : node.getChildren()) self(self, *child, depth + 1);
            };
            for (const auto& root : scene.getRootChildren()) visit(visit, *root, 0);
            if (parent) {
                std::vector<Id> ids;
                for (const auto& item : objectTargets_) ids.push_back(item.node);
                changed = document.reparent(ids, *parent,
                    keepWorld_ ? ProjectDocument::Keep::World : ProjectDocument::Keep::Local);
                notifyObjectChange(changed ? "Parent updated" : "Parent change rejected");
            }
        }
        if (changed) {
            if (created) selectNode(scene, created);
            else selection_.sync(scene);
            const auto* selected = scene.findNode(selectedNodeId());
            for (auto* p = selected ? selected->getParent() : nullptr; p; p = p->getParent())
                revealParents_.insert(p->getId());
            search_[0] = 0;
            ui.options.resetMotionHistory = true;
        }
        ImGui::EndPopup();
    }
    ImGui::EndDisabled();
}

void EditorUI::drawToolbar(PanelContext& ui) {
    const bool scenePresented = ui.presentation.content == EditorDisplayContent::Scene;
    const bool viewportToolsEnabled = scenePresented && !ui.frame.displayLensRemapsCoordinates;
    if (ui.workspace && ui.presentation.layout.compact) {
        if (ImGui::Button(uiText("Panels"))) ui.workspace->temporaryOpen = !ui.workspace->temporaryOpen;
        ImGui::SameLine();
    }
    const bool shortBar = ui.workspace && ImGui::GetContentRegionAvail().x < 46.f * ImGui::GetFontSize();
    if (shortBar) {
        if (ImGui::Button(uiText("Tools"))) ImGui::OpenPopup("Workspace actions");
        if (!ImGui::BeginPopup("Workspace actions")) return;
    }
    if (ui.presentation.layout.presentation && ui.workspace) {
        ImGui::Checkbox(uiText("Stats"), &ui.workspace->showPresentationStats);
    } else {
        ImGui::BeginDisabled(ui.document.previewing());
        if (inspector_.drawHistory(ui.scene, ui.document.history())) {
            ui.options.resetMotionHistory = true;
            // 历史操作可能移除当前节点，先按身份重新解析，再交给其余面板。
            selection_.sync(ui.scene);
        }
        ImGui::EndDisabled();
        if (!shortBar) ImGui::SameLine();
        ImGui::BeginDisabled(!viewportToolsEnabled || ui.document.previewing());
        if (toolButton(uiText("Select (Q)"), gizmoOperation_ == GizmoOperation::Select)) gizmoOperation_ = GizmoOperation::Select;
        if (!shortBar) ImGui::SameLine();
        bool pickFaces = facePicking_;
        if (ImGui::Checkbox(uiText("Pick faces"), &pickFaces)) setFacePicking(pickFaces);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", uiText("Pick faces hint"));
        if (!shortBar) ImGui::SameLine();
        if (toolButton(uiText("Move (W)"), gizmoOperation_ == GizmoOperation::Translate)) gizmoOperation_ = GizmoOperation::Translate;
        if (!shortBar) ImGui::SameLine();
        if (toolButton(uiText("Rotate (E)"), gizmoOperation_ == GizmoOperation::Rotate)) gizmoOperation_ = GizmoOperation::Rotate;
        if (!shortBar) ImGui::SameLine();
        if (toolButton(uiText("Scale (R)"), gizmoOperation_ == GizmoOperation::Scale)) gizmoOperation_ = GizmoOperation::Scale;
        if (!shortBar) ImGui::SameLine();
        if (ImGui::Button(uiText("Focus (F)"))) focusRequested_ = true;
        if (!shortBar) ImGui::SameLine();
        const bool local = space_ == TransformAxisSpace::Local;
        if (ImGui::Button(uiText(local ? "Local axes" : "World axes")))
            space_ = local ? TransformAxisSpace::World : TransformAxisSpace::Local;
        if (!shortBar) ImGui::SameLine();
        ImGui::Checkbox(uiText("Snap"), &snap_);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", uiText("Snap steps"));
        ImGui::EndDisabled();
    }
    if (!viewportToolsEnabled) {
        if (!shortBar) ImGui::SameLine();
        ImGui::TextDisabled(scenePresented ? uiText("Lens preview") : uiText("Read-only preview"));
    }
    const char* maximize = ui.workspace && ui.workspace->maximized ? uiText("Restore (M)") : uiText("Maximize (M)");
    const auto& style = ImGui::GetStyle();
    auto& cameras = ui.document.cameras();
    const bool hasCameras = !cameras.views().empty();
    const auto width = ImGui::CalcTextSize(maximize).x + ImGui::CalcTextSize(uiText("Reset camera")).x +
        style.FramePadding.x * 4 + style.ItemSpacing.x +
        (hasCameras ? ImGui::CalcTextSize(uiText("Cameras")).x + 2.f * style.FramePadding.x + style.ItemSpacing.x : 0.f);
    if (!shortBar) ImGui::SameLine();
    const float remaining = ImGui::GetContentRegionAvail().x;
    const bool overflow = !shortBar && ui.workspace && remaining < width;
    if (overflow) {
        if (ImGui::Button(uiText("More"))) ImGui::OpenPopup("View tools");
        if (!ImGui::BeginPopup("View tools")) return;
    } else if (!shortBar && ui.workspace) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + remaining - width);
    }
    if (hasCameras) {
        const bool editable = viewportToolsEnabled && !ui.document.previewing();
        ImGui::BeginDisabled(!editable);
        if (ImGui::Button(uiText("Cameras"))) ImGui::OpenPopup("Camera views");
        if (ImGui::BeginPopup("Camera views")) {
            const bool add = ImGui::MenuItem(uiText("Capture new camera"));
            const bool update = ImGui::MenuItem(uiText("Update active camera"));
            ImGui::Separator();
            std::string chosen;
            std::size_t number = 0;
            for (const auto& view : cameras.views()) {
                char label[64];
                std::snprintf(label, sizeof(label), uiText("Camera %zu"), ++number);
                ImGui::PushID(view.id.c_str());
                if (ImGui::MenuItem(label, nullptr, view.id == cameras.active())) chosen = view.id;
                ImGui::PopID();
            }
            if (editable && (add || update || !chosen.empty())) {
                const bool ok = add ? cameras.add() : update ? cameras.update() : cameras.select(chosen);
                if (ok) ui.options.resetMotionHistory = true;
                else {
                    dropMessage_ = "Camera unavailable";
                    dropMessageUntil_ = ImGui::GetTime() + 4.;
                }
            }
            ImGui::EndPopup();
        }
        ImGui::EndDisabled();
        if (!shortBar && !overflow && ui.workspace) ImGui::SameLine();
    }
    if (ui.windowControls) {
        ui.windowControls->resetCamera = ImGui::Button(uiText("Reset camera"));
        if (!shortBar && !overflow && ui.workspace) ImGui::SameLine();
    }
    if (ui.workspace && ImGui::Button(maximize)) ui.workspace->toggleMaximized();
    if (shortBar || overflow) ImGui::EndPopup();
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
        inspectedFace.lod = selectedMesh->lod;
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

void EditorUI::updateAssetDrag(Scene& scene, ProjectDocument& document, const PresentedViewport* previous, bool cancel) {
    const auto point = pointerInput_.pointer;
    assetMoved_ |= glm::distance(point, assetOrigin_) >= ImGui::GetIO().MouseDragThreshold;
    const bool stop = cancel || !previous || previous->scene != scene.getInstanceId();
    ignoreAssetClick_ = stop || assetMoved_;
    if (!stop && pointerInput_.leftDown) {
        if (assetMoved_) ImGui::SetTooltip("%s", uiText(assetDrag_->kind() == AssetKind::Model ?
            "Drop model in viewport" : "Drop material on slot"));
        return;
    }
    auto drag = std::move(*assetDrag_);
    assetDrag_.reset();
    if (stop || !assetMoved_) return;
    dropMessageUntil_ = ImGui::GetTime() + 4.;

    // 拖动中 ImGui 仍捕获左键，不能用 WantCaptureMouse 判断落点是否被面板覆盖。
    const bool overWindow = ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    Mesh* destination = nullptr;
    if (overWindow && materialSlotRect_.contains(point)) {
        const auto pinned = selection_.locked();
        destination = (pinned.node ? pinned : selection_.primary()).mesh(scene);
        if (!destination) {
            dropMessage_ = "Drop expired";
            return;
        }
    } else if (overWindow || !previous->layout.visible.contains(point)) {
        dropMessage_ = "Drop outside";
        return;
    }
    const auto drop = document.dropAsset(drag, destination);
    switch (drop.result) {
    case AssetDropResult::Applied:
        if (drop.root) selectNode(scene, drop.root);
        dropMessage_ = drop.root ? "Model added at source transform" : "Material assigned";
        break;
    case AssetDropResult::Expired: dropMessage_ = "Drop expired"; break;
    case AssetDropResult::Unchanged: dropMessage_ = "Same material"; break;
    case AssetDropResult::Rejected: dropMessage_ = "Drop rejected"; break;
    case AssetDropResult::WrongKind: dropMessage_ = destination ? "Material required" : "Model required"; break;
    }
}

void EditorUI::drawAssets(PanelContext& ui) {
    const auto nodes = ui.scene.getMeshNodes();
    std::unordered_map<const MeshAsset*, std::size_t> references;
    for (auto* node : nodes)
        for (const auto& mesh : node->getMeshes())
            if (const auto& geometry = mesh->geometryAsset()) ++references[geometry.get()];

    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float em = ImGui::GetFontSize();
    const float available = ImGui::GetContentRegionAvail().x;
    const int columns = (std::max)(1, int((available + gap) / (8.f * em + gap)));
    const float width = std::floor((available + gap) / columns) - gap;
    const float height = 5.f * em;
    int index = 0;
    for (auto* node : nodes) {
        for (const auto& mesh : node->getMeshes()) {
            if (index++ % columns) ImGui::SameLine();
            ImGui::PushID(mesh.get());
            const auto start = ImGui::GetCursorScreenPos();
            const SelectionItem slot{node->getId(), mesh->slotId()};
            const bool clicked = ImGui::Selectable("##Asset", selection_.primary() == slot, 0, {width, height});
            const bool enabled = ui.presentation.content == EditorDisplayContent::Scene && !ui.frame.displayLensRemapsCoordinates &&
                !ui.document.previewing() && pointerInput_.focused && !pointerInput_.popup && !pointerInput_.rightDown;
            if (enabled && ImGui::IsItemClicked() && !assetDrag_) {
                // 色块引用基础材质，导入对象的文字区引用整个来源模型。
                const auto kind = mesh->sourceModel && pointerInput_.pointer.y >= start.y + em * 2.3f ?
                    AssetKind::Model : AssetKind::Material;
                const auto pinned = selection_.locked();
                const auto* destination = (pinned.node ? pinned : selection_.primary()).mesh(ui.scene);
                assetDrag_ = AssetDrag::capture(ui.scene, *mesh, kind, destination);
                assetOrigin_ = pointerInput_.pointer;
                assetMoved_ = false;
            }
            if (enabled && clicked && !ignoreAssetClick_) choose(ui.scene, slot);
            ImGui::PopID();
            if (!ImGui::IsItemVisible()) continue;
            // 色卡只预览槽的线性基色参数。这里转换成界面码值，不借用材质纹理或场景附件。
            auto* draw = ImGui::GetWindowDrawList();
            const auto& geometry = mesh->geometryAsset();
            const auto color = materialPreviewColor(mesh->resolvedMaterial().diffuseColor);
            std::string label = nodeCaption(*node);
            if (!mesh->name.empty() && mesh->name != node->GetName()) label += std::string(" / ") + meshCaption(*mesh);
            const auto caption = compactLabel(label, width - gap);
            const auto count = geometry ? references.at(geometry.get()) : 0;
            const auto detail = geometry ? std::to_string(count) + (count == 1 ? uiText(" reference") : uiText(" references")) : uiText("Missing geometry");
            const float x = start.x + gap * .5f;
            draw->AddRectFilled({x, start.y + gap * .5f}, {start.x + width - gap * .5f, start.y + em * 2.3f},
                ImGui::GetColorU32({color.r, color.g, color.b, 1.f}), ImGui::GetStyle().FrameRounding);
            draw->AddText({x, start.y + em * 2.5f}, ImGui::GetColorU32(ImGuiCol_Text), caption.c_str());
            draw->AddText({x, start.y + em * 3.7f}, ImGui::GetColorU32(ImGuiCol_TextDisabled), detail.c_str());
            if (ImGui::IsItemHovered() && !assetDrag_) {
                ImGui::BeginTooltip();
                ImGui::Text(uiText("%s\nBase color (sRGB) %.2f  %.2f  %.2f\n%zu vertices, %s"),
                    label.c_str(), color.r, color.g, color.b, geometry ? geometry->vertices.size() : 0, detail.c_str());
                ImGui::TextUnformatted(uiText("Drop material on slot"));
                if (mesh->sourceModel) ImGui::TextUnformatted(uiText("Drop model in viewport"));
                ImGui::EndTooltip();
            }
        }
    }
}

void EditorUI::drawPanel(PanelContext& ui, WorkspacePanel panel) {
    using Panel = WorkspacePanel;
    auto& scene = ui.scene;
    auto& modelAction = ui.model;
    auto& textures = ui.textures;
    const auto& textureAction = ui.texture;
    switch (panel) {
    case Panel::Hierarchy: {
        ImGui::BeginDisabled(ui.presentation.content != EditorDisplayContent::Scene || ui.frame.displayLensRemapsCoordinates);
        const float remaining = ImGui::GetContentRegionAvail().x;
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const float actionWidth = ImGui::CalcTextSize(uiText("Objects")).x + ImGui::GetStyle().FramePadding.x * 2.f;
        const bool sameRow = remaining >= ImGui::CalcTextSize(uiText("Add light or fog")).x +
            ImGui::GetStyle().FramePadding.x * 2.f + gap + actionWidth;
        if (const auto value = lightingMenu(ui.frame.view, sameRow ? remaining - actionWidth - gap : -1.f)) {
            if (const auto id = ui.document.lighting().add(*value)) {
                selection_.choose(scene, {id});
                face_.index.reset();
                search_[0] = 0;
                if (value->fog && !ui.document.effects().bound()) enableLocalFog(ui.options);
                ui.options.resetMotionHistory = true;
            }
        }
        if (sameRow) ImGui::SameLine();
        drawObjectMenu(ui);
        ImGui::EndDisabled();
        ImGui::SetNextItemWidth(-1.f);
        ImGui::InputTextWithHint("##Search", uiText("Search hierarchy"), search_, sizeof(search_));
        const bool filtered = search_[0] != 0;
        if (filtered) {
            matchingNodes_.clear();
            const auto collect = [&](const auto& self, const SceneNode& node) -> void {
                if (node.GetName().find(search_) != std::string::npos ||
                    std::string_view(nodeCaption(node)).find(search_) != std::string_view::npos) {
                    for (auto* parent = &node; parent; parent = parent->getParent()) {
                        if (!matchingNodes_.insert(parent->getId()).second) break;
                    }
                }
                for (const auto& child : node.getChildren()) self(self, *child);
            };
            for (const auto& object : scene.getRootChildren()) collect(collect, *object);
        }
        for (const auto& object : scene.getRootChildren())
            drawHierarchyNode(scene, *object, ui.document, filtered);
        // 城区、湖面可能铺满视口，层级列表末尾的空白也可取消选择。
        if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
            ImGui::GetIO().MousePos.y >= ImGui::GetCursorScreenPos().y && !ImGui::GetIO().KeyMods &&
            !dragging(ui.document)) clearSelection();
        revealParents_.clear();
        break;
    }
    case Panel::Inspector: drawInspector(ui); break;
    case Panel::Environment:
    case Panel::Rendering: {
        auto& effects = ui.document.effects();
        const auto prior = ui.options;
        if (panel == Panel::Environment) {
            ImGui::BeginDisabled(ui.document.previewing() || ui.presentation.content != EditorDisplayContent::Scene);
            drawParticles(ui.scene, ui.document, ui.frame.view);
            ImGui::EndDisabled();
            drawEnvironment(ui.options, ui.frame, ui.presentation);
        } else drawRendering(ui.options, ui.frame, ui.presentation.content != EditorDisplayContent::None,
            ui.windowControls, ui.renderer);
        // 诊断视图保留雾切片和时域调试的退出控件，只拒绝项目持久字段的变化。
        const bool readOnly = ui.presentation.content != EditorDisplayContent::Scene;
        const bool continuing = effects.active();
        const bool preview = ImGui::IsMouseDown(0) || ImGui::GetIO().WantTextInput || continuing;
        if (!effects.acceptPanel(prior, preview, readOnly || cancelEffectDrag_ || !pointerInput_.focused)) {
            dropMessage_ = "Invalid effect or volume settings";
            dropMessageUntil_ = ImGui::GetTime() + 4.;
        }
        if (readOnly && continuing) {
            effects.finish(false);
            cancelEffectDrag_ = true;
            effectPopup_ = 0;
        } else if (effects.active() && !continuing) {
            effectPopup_ = effectPopup(true);
        }
        break;
    }
    case Panel::Imports:
        if (modelAction.busy) modelAction.cancel = ImGui::Button(uiText("Cancel Import"));
        else if (ImGui::Button(uiText("Load Model"))) openModelDialog_ = true;
        if (!modelAction.status.empty()) ImGui::TextUnformatted(uiMessage(modelAction.status).c_str());
        if (modelAction.retryable) modelAction.retry = ImGui::Button(uiText("Retry Import"));
        ImGui::BeginDisabled(textures.busy());
        if (textureAction.target && textureAction.target->resolve(scene) && textureAction.label &&
            ImGui::Button(uiText(textureAction.label)))
            textures.choose(scene, *textureAction.target, "map.baseColor");
        ImGui::EndDisabled();
        if (!textures.status().empty()) ImGui::TextWrapped("%s", uiText(textures.status().c_str()));
        if (textures.busy() && !textures.choosing() && ImGui::Button(uiText("Cancel image"))) textures.cancel();
        break;
    case Panel::Assets: drawAssets(ui); break;
    case Panel::Console: drawConsole(); break;
    case Panel::Profiler: drawProfiler(ui.renderer, ui.assets, ui.windowControls, memoryPage_, ui.options); break;
    case Panel::Graph: drawGraph(ui.renderer, ui.windowControls); break;
    }
}

void EditorUI::drawGroup(PanelContext& ui, WorkspaceDock& dock, DockRegion region, WorkspaceRect rect) {
    const auto& layout = ui.presentation.layout;
    const int tabHeight = layout.units(34);
    if (rect.size.x <= 0 || rect.size.y <= tabHeight) return;
    auto& workspace = *ui.workspace;
    const auto& group = workspace.group(region);
    const bool compact = ui.presentation.layout.compact;
    // 顶栏可在本帧切换模式。旧矩形尚在时也不能重复提交已移到另一区域的面板。
    if (!compact && group.collapsed) return;
    // 同一帧的页签高亮与内容必须一致，点击在下一次排版时生效。
    const auto active = compact ? temporaryPanel_ : group.active;
    if (!compact) rect = dock.split(region, rect);
    constexpr const char* names[]{"Left tabs", "Right tabs", "Bottom tabs"};
    beginPanel(names[static_cast<unsigned>(region)], {rect.origin, {rect.size.x, tabHeight}});
    if (compact) {
        ImGui::SetNextItemWidth(-float(layout.units(65)));
        if (ImGui::BeginCombo("##Panel", uiText(panelKey(temporaryPanel_)))) {
            for (auto dock : {DockRegion::Left, DockRegion::Right, DockRegion::Bottom})
                for (auto tab : workspace.group(dock).tabs)
                    if (ImGui::Selectable(uiText(panelKey(tab)), tab == temporaryPanel_)) temporaryPanel_ = tab;
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button(uiText("Close"))) workspace.temporaryOpen = false;
    } else {
        dock.tabs(region);
    }
    ImGui::End();
    rect.origin.y += tabHeight;
    rect.size.y -= tabHeight;
    beginPanel(panelKey(active), rect, true);
    ImGui::PushTextWrapPos();
    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * .53f);
    drawPanel(ui, active);
    ImGui::PopItemWidth();
    ImGui::PopTextWrapPos();
    ImGui::End();
}

void EditorUI::drawStatus(PanelContext& ui) {
    const auto& layout = ui.presentation.layout;
    const auto& frame = ui.frame;
    const auto status = ui.windowControls ? ui.windowControls->applied : ViewerWindowStatus{uiText("Viewer"), uiText("Window")};
    beginPanel("Workspace status", layout.status);
    ImGui::SetCursorPosY(std::floor((layout.status.size.y - ImGui::GetFontSize()) * .5f));
    if (dropMessage_ && ImGui::GetTime() < dropMessageUntil_) {
        ImGui::TextUnformatted(uiText(dropMessage_));
        ImGui::End();
        return;
    }
    if (transformRejected_ || !inspector_.status().empty()) {
        ImGui::TextColored({1.f, .65f, .3f, 1.f}, "%s", layout.needsTemporaryPanels() ? uiText("! Edit") : uiText("! Edit rejected"));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", transformRejected_ ? uiText("Transform rejected") : inspector_.status().c_str());
        ImGui::SameLine();
    }
    const bool shortBar = ImGui::GetContentRegionAvail().x < ImGui::GetFontSize() * 60.f;
    if (shortBar && ImGui::SmallButton(uiText("Scene"))) ImGui::OpenPopup("Scene status");
    if (!shortBar || ImGui::BeginPopup("Scene status")) {
        ImGui::Text("%.*s  |  %s", int(status.backend.size()), status.backend.data(),
            uiMessage(status.presentMode).c_str());
        if (!shortBar) ImGui::SameLine();
        ImGui::Text(uiText("Scene %d x %d  |  Display %d x %d"),
            frame.sceneExtent.x, frame.sceneExtent.y, frame.displayExtent.x, frame.displayExtent.y);
        if (!shortBar) ImGui::SameLine();
        if (frame.appliedSsaa != SsaaScale::Off) ImGui::Text("SSAA %.1fx", ssaaFactor(frame.appliedSsaa));
        else ImGui::Text("%s %ux", upscalerModeText(frame.appliedUpscaler), frame.sceneSamples);
        if (shortBar) ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (status.presentationFps > 0.) ImGui::Text("%.1f FPS", status.presentationFps);
    else ImGui::TextDisabled(uiText("Sampling FPS"));
    if (!layout.presentation) {
        ImGui::SameLine();
        if (ImGui::SmallButton(uiText("Profiler"))) {
            showPanel(*ui.workspace, WorkspacePanel::Profiler, layout.needsTemporaryPanels());
        }
    }
    ImGui::End();
}

void EditorUI::drawWorkspace(PanelContext& ui) {
    const auto& layout = ui.presentation.layout;
    beginPanel("Workspace header", layout.header);
    drawFiles(ui);
    ImGui::End();
    beginPanel("Workspace tools", layout.toolbar);
    drawToolbar(ui);
    ImGui::End();
    if (layout.status.size.y) drawStatus(ui);

    WorkspaceDock dock(*ui.workspace, layout);
    if (!layout.compact) {
        drawGroup(ui, dock, DockRegion::Left, layout.left);
        drawGroup(ui, dock, DockRegion::Bottom, layout.bottom);
        drawGroup(ui, dock, DockRegion::Right, layout.right);
    } else if (layout.temporary.size.x) {
        drawGroup(ui, dock, DockRegion::Right, layout.temporary);
    }
    dock.finish();
}

void EditorUI::draw(Renderer& renderer, Scene& scene, AssetManager& assetManager,
    const RenderedFrame& frame, const EditorPresentation& presentation,
    RenderFrameOptions& frameOptions, ModelImportAction& modelAction, ProjectDocument& document,
    MaterialTextures& textures, const MaterialTextureAction& textureAction, EditorWindowControls* windowControls,
    ProjectInteraction* project, Workspace* workspace) {
    if (frameOptions.screenSpaceReflection.measureTrace) {
        reflectionSample_ = ReflectionSample{renderer.readLastScreenSpaceReflectionMetrics()};
        frameOptions.screenSpaceReflection.measureTrace = false;
    }
    // 诊断画面和镜头重采样不再与场景投影对齐，视口工具共用这一呈现条件。
    const bool scenePresented = presentation.content == EditorDisplayContent::Scene;
    const bool viewportToolsEnabled = scenePresented && !frame.displayLensRemapsCoordinates;

    // 在解析面板目标前处理快捷键。窄窗工具菜单即使未展开也沿用相同的命令入口。
    selection_.sync(scene);
    PanelContext ui{renderer, scene, assetManager, frame, presentation, frameOptions, modelAction, document,
        textures, textureAction, windowControls, project, workspace};
    if (!workspace && editKey_ == WorkbenchKey::Escape) clearSelection();
    if (viewportToolsEnabled && !presentation.layout.presentation && !dragging(document)) {
        if (editKey_ == WorkbenchKey::DeleteObject) deleteSelection(ui);
        if ((editKey_ == WorkbenchKey::Undo || editKey_ == WorkbenchKey::Redo) &&
            inspector_.applyHistory(scene, document.history(), editKey_ == WorkbenchKey::Undo)) {
            selection_.sync(scene);
            frameOptions.resetMotionHistory = true;
        }
    }
    editKey_ = WorkbenchKey::None;
    materialSlotRect_ = {};
    if (workspace) drawWorkspace(ui);
    else {
        // 嵌入式调用方没有项目工作区，仍使用同一组检查器。
        ImGui::SetNextWindowSize(ImVec2(400, 300), ImGuiCond_FirstUseEver);
        if (ImGui::Begin(chineseUi() ? "渲染引擎编辑器" : "Render Engine Editor")) {
            drawFiles(ui);
            drawToolbar(ui);
            drawWindowControls(ui.windowControls);
            ui.windowControls = nullptr;
            for (auto panel : {WorkspacePanel::Inspector, WorkspacePanel::Hierarchy, WorkspacePanel::Rendering,
                WorkspacePanel::Environment, WorkspacePanel::Imports}) drawPanel(ui, panel);
        }
        ImGui::End();
    }

    selection_.sync(scene);
    auto* selectedObject = scene.findNode(selectedNodeId());
    auto* selectedMesh = selection_.primary().mesh(scene);
    const auto& image = presentation.layout.image;
    face_.validate(scene, selectedMesh);
    const auto& visible = presentation.layout.visible;
    if (!presentation.layout.presentation && viewportToolsEnabled && visible.size.x > 0) {
        const ImVec2 start(float(visible.origin.x), float(visible.origin.y));
        const ImVec2 end(start.x + visible.size.x, start.y + visible.size.y);
        auto* foreground = ImGui::GetForegroundDrawList();
        foreground->PushClipRect(start, end, true);
        lightIcons(scene, frame.view, image, presentation.layout.uiScale, true);
        if (box_ && box_->moved) {
            const auto a = glm::min(box_->press.pointer, pointerInput_.pointer);
            const auto b = glm::max(box_->press.pointer, pointerInput_.pointer);
            foreground->AddRectFilled({a.x, a.y}, {b.x, b.y}, IM_COL32(65, 153, 244, 35));
            foreground->AddRect({a.x, a.y}, {b.x, b.y}, IM_COL32(94, 183, 255, 255));
        }
        for (auto item : selection_.items()) {
            const auto* other = scene.findNode(item.node);
            if (other == selectedObject || !scene.isVisibleInHierarchy(other)) continue;
            if (!item.slot) drawLightingExtent(*other, frame.view, image);
            drawSelectionOutline(foreground, frame.view.viewProjection(), image,
                scene.visibleWorldBounds(*other, item.mesh(scene)));
        }
        if (!scene.isVisibleInHierarchy(selectedObject)) {
            foreground->PopClipRect();
            return;
        }
        if (!selectedMesh) drawLightingExtent(*selectedObject, frame.view, image);
        transformGizmo(scene, scene.visibleWorldBounds(*selectedObject, selectedMesh), frame.view, image, presentation.layout.uiScale, nullptr);
        foreground->PopClipRect();
        if (face_.index && selectedMesh->visible) {
            auto* background = ImGui::GetBackgroundDrawList();
            background->PushClipRect(start, end, true);
            drawSelectedFace(*selectedObject, *selectedMesh, *face_.index, frame.view, image);
            background->PopClipRect();
        }
    }
}

}
