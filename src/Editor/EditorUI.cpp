#include "EditorUI.h"

#include <imgui.h>
#include <ImGuiFileDialog.h>

#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Scene/Mesh.h>
#include <Engine/Assets/Material.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Renderer/RenderQueue.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Renderer/Volume/VolumeProfile.h>

#include <glm/gtc/matrix_inverse.hpp>

#include <array>
#include <cfloat>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace realtimerenderingengine {

namespace {

const std::array<glm::vec3, 3> kWorldAxes = {
    glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f)
};
const std::array<ImU32, 3> kAxisColors = {
    IM_COL32(235, 75, 75, 255), IM_COL32(90, 220, 110, 255), IM_COL32(80, 140, 245, 255)
};
const std::array<std::array<glm::vec3, 2>, 3> kRotationPlaneBases = {{
    {{ glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f) }}, // 法线沿 X 轴，投影到 YZ 平面
    {{ glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(1.0f, 0.0f, 0.0f) }}, // 法线沿 Y 轴，投影到 ZX 平面
    {{ glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f) }}  // 法线沿 Z 轴，投影到 XY 平面
}};

std::string animationItemLabel(const std::string& name, const char* prefix, std::size_t index) {
    return name.empty() ? prefix + std::to_string(index + 1) : name;
}

bool chooseAnimationClip(const char* label, const ModelAsset& asset, std::optional<ModelClipSample>& clip) {
    const auto current = clip ? animationItemLabel(asset.animations[clip->clip].name, "Clip ", clip->clip) : "Rest Pose";
    if (!ImGui::BeginCombo(label, current.c_str())) return false;
    bool changed = false;
    if (ImGui::Selectable("Rest Pose", !clip) && clip) {
        clip.reset();
        changed = true;
    }
    for (std::size_t index = 0; index < asset.animations.size(); ++index) {
        ImGui::PushID(static_cast<int>(index));
        const auto name = animationItemLabel(asset.animations[index].name, "Clip ", index);
        const bool selected = clip && clip->clip == index;
        if (ImGui::Selectable(name.c_str(), selected) && !selected) {
            clip = ModelClipSample{index, 0.};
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

void drawModelAnimation(Scene& scene, SceneNode::Id selected) {
    const auto* playback = scene.modelPlayback(selected);
    if (!playback || playback->asset().animations.empty() ||
        !ImGui::CollapsingHeader("Animation", ImGuiTreeNodeFlags_DefaultOpen)) return;
    const auto& asset = playback->asset();
    auto state = playback->state();
    bool changed = chooseAnimationClip("Clip A", asset, state.sample.first);
    changed |= drawAnimationTime("Time A (s)", asset, state.sample.first);
    changed |= chooseAnimationClip("Clip B", asset, state.sample.second);
    changed |= drawAnimationTime("Time B (s)", asset, state.sample.second);
    changed |= ImGui::SliderFloat("Blend A to B", &state.sample.blend, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);

    const auto hasPlayingClip = [&] {
        return (state.sample.first && state.sample.blend < 1.f) || (state.sample.second && state.sample.blend > 0.f);
    };
    if (ImGui::Button(state.playing ? "Pause" : "Play")) {
        state.playing = !state.playing;
        if (state.playing && !hasPlayingClip()) {
            state.sample.first = ModelClipSample{0, 0.};
            state.sample.blend = 0.f;
        }
        changed = true;
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(state.playing || !hasPlayingClip() || state.rate == 0.);
    const bool step = ImGui::Button("Step 1/30 s");
    ImGui::EndDisabled();
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Loop", &state.looping);
    constexpr double slow = .1, fast = 4.;
    changed |= ImGui::SliderScalar("Playback Speed", ImGuiDataType_Double, &state.rate,
        &slow, &fast, "%.2f x", ImGuiSliderFlags_AlwaysClamp);

    const auto root = scene.modelPlaybackRootId(selected);
    if (changed && !scene.setModelPlayback(root, state))
        ImGui::TextDisabled("Could not apply animation state");
    else if (step && !scene.stepModelPlayback(root, 1. / (30. * std::abs(state.rate))))
        ImGui::TextDisabled("Could not step animation");
}

void drawModelMorph(Scene& scene, SceneNode::Id selected, const Mesh& mesh) {
    const auto binding = scene.modelMorphAttachment(selected, mesh.slotId());
    const auto* playback = binding ? scene.modelPlayback(selected) : nullptr;
    if (!playback || !ImGui::CollapsingHeader("Morph Targets")) return;
    const auto& weights = playback->pose()->nodes[binding->node].morphWeights[binding->attachment];
    const auto& targets = mesh.source->deformation->morphTargets;
    auto state = playback->state();
    bool changed = false;
    for (std::size_t i = 0; i < weights.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        float weight = weights[i];
        const float minimum = (std::min)(-1.f, weight), maximum = (std::max)(1.f, weight);
        const ModelMorphKey key{binding->node, binding->attachment, i};
        const auto name = animationItemLabel(targets[i].name, "Target ", i);
        if (ImGui::SliderFloat(name.c_str(), &weight, minimum, maximum, "%.3f")) {
            state.morphOverrides[key] = weight;
            changed = true;
        }
        if (state.morphOverrides.count(key) && ImGui::SmallButton("Use Animation")) {
            state.morphOverrides.erase(key);
            changed = true;
        }
        ImGui::PopID();
    }
    if (changed && !scene.setModelPlayback(scene.modelPlaybackRootId(selected), std::move(state)))
        ImGui::TextDisabled("Could not apply morph weight");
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
    // 相机几乎沿旋转平面观察时，求交距离不稳定；保留上一帧角度即可。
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

} // 匿名命名空间结束

void EditorUI::drawHierarchyNode(SceneNode& object, SceneNode*& selectedObject, Mesh*& selectedMesh) {
    const auto& meshes = object.getMeshes();
    const auto& children = object.getChildren();
    const bool hasChildren = !children.empty() || !meshes.empty();
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth;
    if (!hasChildren) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (selectedObject == &object && !selectedMesh) flags |= ImGuiTreeNodeFlags_Selected;

    const std::string name = object.GetName().empty() ? "SceneNode" : object.GetName();
    ImGui::PushID(&object);
    const bool isOpen = ImGui::TreeNodeEx(name.c_str(), flags);
    if (ImGui::IsItemClicked()) {
        // 节点选择与网格选择是两种层级：选节点不会暗中替换为第一个 Mesh。
        selectedObject = &object;
        selectedMesh = nullptr;
        selectedFace_.reset();
    }

    if (isOpen && hasChildren) {
        for (size_t index = 0; index < meshes.size(); ++index) {
            Mesh* mesh = meshes[index].get();
            std::string meshName = mesh->name.empty() ? "Mesh" : mesh->name;
            meshName += "  [slot " + std::to_string(mesh->slotId()) + "]";
            if (!mesh->visible) meshName += " (hidden)";
            ImGui::PushID(mesh);
            if (ImGui::Selectable(meshName.c_str(), selectedObject == &object && selectedMesh == mesh)) {
                selectedObject = &object;
                selectedMesh = mesh;
                selectedFace_.reset();
            }
            ImGui::PopID();
        }
        for (const auto& child : children) {
            drawHierarchyNode(*child, selectedObject, selectedMesh);
        }
        ImGui::TreePop();
    }
    ImGui::PopID();
}

void EditorUI::applyGizmoDelta(SceneNode& object, const CameraView& view, const glm::vec2& viewportSize,
    const glm::vec2& mousePosition) {
    if (activeGizmoAxis_ < 0 || activeGizmoAxis_ > 3) {
        return;
    }

    Transform& transform = object.getTransform();

    const glm::vec2 pixelDelta = mousePosition - gizmoDragStartMouse_;
    const float axisPixels = glm::dot(pixelDelta, gizmoDragAxisScreen_);
    if (gizmoOperation_ == GizmoOperation::Scale && activeGizmoAxis_ == 3) {
        const float uniformFactor = glm::max(0.01f, 1.0f + axisPixels * 0.01f);
        transform.setLocalScale(gizmoDragStartScale_ * uniformFactor);
        return;
    }
    if (gizmoOperation_ == GizmoOperation::Translate) {
        const glm::vec3 worldDelta = gizmoAxisWorld_ * (axisPixels * gizmoWorldPerPixel_);
        glm::vec3 localDelta = worldDelta;
        if (const auto* parent = object.getParent()) {
            const glm::mat4 parentInverse = glm::inverse(parent->getTransform().worldMatrix());
            localDelta = glm::vec3(parentInverse * glm::vec4(worldDelta, 0.0f));
        }
        transform.setLocalPosition(gizmoDragStartPosition_ + localDelta);
    }
    else if (gizmoOperation_ == GizmoOperation::Rotate) {
        glm::vec3 hitPoint;
        if (!intersectMouseRayPlane(view, mousePosition, viewportSize,
            gizmoPivot_, gizmoRotationPlaneNormal_, hitPoint)) {
            return;
        }
        const glm::vec3 currentVector = hitPoint - gizmoPivot_;
        if (glm::dot(currentVector, currentVector) < 1e-8f) {
            return;
        }
        const glm::vec3 normalizedCurrent = glm::normalize(currentVector);
        // 右手系有符号夹角：轴方向决定正负，鼠标在环上沿哪个方向移动都稳定。
        const float angleRadians = std::atan2(
            glm::dot(gizmoRotationPlaneNormal_, glm::cross(gizmoRotationStartVector_, normalizedCurrent)),
            glm::dot(gizmoRotationStartVector_, normalizedCurrent));
        auto rotation = gizmoDragStartRotation_;
        rotation[activeGizmoAxis_] += glm::degrees(angleRadians);
        transform.setLocalRotation(rotation);
    }
    else if (gizmoOperation_ == GizmoOperation::Scale) {
        auto scale = gizmoDragStartScale_;
        scale[activeGizmoAxis_] = glm::max(0.01f,
            gizmoDragStartScale_[activeGizmoAxis_] + axisPixels * gizmoWorldPerPixel_);
        transform.setLocalScale(scale);
    }
}

bool EditorUI::transformGizmo(SceneNode& object, const Bounds& selectionBounds, const CameraView& view,
    const WorkspaceRect& image, ProjectDocument* input) {
    Transform& transform = object.getTransform();

    const glm::mat4 viewProjection = view.viewProjection();
    gizmoPivot_ = glm::vec3(transform.worldMatrix()[3]);
    const float cameraDistance = glm::max(glm::length(view.position - gizmoPivot_), 0.25f);
    const float axisLength = cameraDistance * 0.16f;

    ImDrawList* drawList = ImGui::GetForegroundDrawList();
    if (!input) drawSelectionOutline(drawList, viewProjection, image, selectionBounds);
    if (gizmoOperation_ == GizmoOperation::Select) return false;

    ImVec2 pivotScreen;
    if (!projectWorldPoint(gizmoPivot_, viewProjection, image, pivotScreen)) return false;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    std::array<ImVec2, 3> endPoints;
    std::array<glm::vec2, 3> dragDirections;
    std::array<std::vector<ImVec2>, 3> rotationRings;
    std::array<bool, 3> visibleAxes{};
    int hoveredAxis = -1;
    float nearestDistance = 10.0f;
    for (int axis = 0; axis < 3; ++axis) {
        if (!projectWorldPoint(gizmoPivot_ + kWorldAxes[axis] * axisLength, viewProjection,
            image, endPoints[axis])) continue;
        visibleAxes[axis] = true;
        dragDirections[axis] = glm::vec2(endPoints[axis].x - pivotScreen.x, endPoints[axis].y - pivotScreen.y);
        float distance = distanceToSegment(mouse, pivotScreen, endPoints[axis]);
        if (gizmoOperation_ == GizmoOperation::Rotate) {
            constexpr int segments = 48;
            const float ringRadius = axisLength * 0.82f;
            for (int segment = 0; segment <= segments; ++segment) {
                const float angle = (static_cast<float>(segment) / static_cast<float>(segments)) * glm::two_pi<float>();
                const glm::vec3 ringPoint = gizmoPivot_ + ringRadius *
                    (std::cos(angle) * kRotationPlaneBases[axis][0] + std::sin(angle) * kRotationPlaneBases[axis][1]);
                ImVec2 screenPoint;
                if (projectWorldPoint(ringPoint, viewProjection, image, screenPoint)) {
                    rotationRings[axis].push_back(screenPoint);
                }
            }
            distance = 10.0f;
            for (size_t point = 1; point < rotationRings[axis].size(); ++point) {
                distance = glm::min(distance, distanceToSegment(mouse, rotationRings[axis][point - 1], rotationRings[axis][point]));
            }
            ImVec2 dragPoint;
            if (projectWorldPoint(gizmoPivot_ + ringRadius * kRotationPlaneBases[axis][0], viewProjection,
                image, dragPoint)) {
                dragDirections[axis] = glm::vec2(dragPoint.x - pivotScreen.x, dragPoint.y - pivotScreen.y);
            }
        }
        if (distance < nearestDistance) {
            nearestDistance = distance;
            hoveredAxis = axis;
        }
    }

    if (gizmoOperation_ == GizmoOperation::Scale) {
        const float centerDistance = std::sqrt((mouse.x - pivotScreen.x) * (mouse.x - pivotScreen.x) +
            (mouse.y - pivotScreen.y) * (mouse.y - pivotScreen.y));
        if (centerDistance < 10.0f) hoveredAxis = 3;
    }

    if (!input) {
        for (int axis = 0; axis < 3; ++axis) {
            if (!visibleAxes[axis]) continue;
            const ImU32 color = activeGizmoAxis_ == axis ? IM_COL32(255, 220, 70, 255) : kAxisColors[axis];
            if (gizmoOperation_ == GizmoOperation::Rotate) {
                // 旋转模式以屏幕圆环作为可视提示；拖动轴向投影可调整相应 Euler 分量。
                for (size_t point = 1; point < rotationRings[axis].size(); ++point) {
                    drawList->AddLine(rotationRings[axis][point - 1], rotationRings[axis][point], color, 2.5f);
                }
            }
            else {
                drawList->AddLine(pivotScreen, endPoints[axis], color, 3.0f);
                if (gizmoOperation_ == GizmoOperation::Scale) {
                    drawList->AddRectFilled(ImVec2(endPoints[axis].x - 5.0f, endPoints[axis].y - 5.0f),
                        ImVec2(endPoints[axis].x + 5.0f, endPoints[axis].y + 5.0f), color);
                }
                else {
                    // Move 模式使用箭头而不是圆点，清晰表达可沿该轴正方向平移。
                    const glm::vec2 axisDirection(endPoints[axis].x - pivotScreen.x,
                        endPoints[axis].y - pivotScreen.y);
                    const float axisLengthOnScreen = glm::length(axisDirection);
                    if (axisLengthOnScreen > 1e-4f) {
                        const glm::vec2 direction = axisDirection / axisLengthOnScreen;
                        const glm::vec2 perpendicular(-direction.y, direction.x);
                        const ImVec2 base(endPoints[axis].x - direction.x * 14.0f,
                            endPoints[axis].y - direction.y * 14.0f);
                        drawList->AddTriangleFilled(endPoints[axis],
                            ImVec2(base.x + perpendicular.x * 6.0f, base.y + perpendicular.y * 6.0f),
                            ImVec2(base.x - perpendicular.x * 6.0f, base.y - perpendicular.y * 6.0f), color);
                    }
                }
            }
        }
        if (gizmoOperation_ == GizmoOperation::Scale) {
            const ImU32 centerColor = activeGizmoAxis_ == 3 ? IM_COL32(255, 220, 70, 255) : IM_COL32(240, 240, 240, 255);
            drawList->AddRectFilled(ImVec2(pivotScreen.x - 6.0f, pivotScreen.y - 6.0f),
                ImVec2(pivotScreen.x + 6.0f, pivotScreen.y + 6.0f), centerColor);
        }
        else {
            drawList->AddCircleFilled(pivotScreen, 5.0f, IM_COL32(240, 240, 240, 255));
        }

        return false;
    }

    const auto localMouse = glm::vec2(mouse.x, mouse.y) - glm::vec2(image.origin);
    const bool mouseAvailable = !ImGui::GetIO().WantCaptureMouse;
    if (activeGizmoAxis_ < 0 && hoveredAxis >= 0 && mouseAvailable &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        activeGizmoAxis_ = hoveredAxis;
        gizmoDragStartMouse_ = localMouse;
        const glm::vec2 projectedAxis = hoveredAxis == 3 ? glm::vec2(0.707f, -0.707f) : dragDirections[hoveredAxis];
        const float projectedAxisLength = glm::length(projectedAxis);
        gizmoDragAxisScreen_ = projectedAxisLength > 1e-4f ? projectedAxis / projectedAxisLength : glm::vec2(1.0f, 0.0f);
        gizmoAxisWorld_ = hoveredAxis == 3 ? glm::vec3(0.0f) : kWorldAxes[hoveredAxis];
        gizmoDragStartPosition_ = transform.localPosition();
        gizmoDragStartRotation_ = transform.localRotation();
        gizmoDragStartScale_ = transform.localScale();
        gizmoWorldPerPixel_ = hoveredAxis != 3 && projectedAxisLength > 1e-4f
            ? axisLength / projectedAxisLength : 0.0f;
        if (gizmoOperation_ == GizmoOperation::Rotate) {
            gizmoRotationPlaneNormal_ = kWorldAxes[hoveredAxis];
            glm::vec3 hitPoint;
            if (!intersectMouseRayPlane(view, gizmoDragStartMouse_, glm::vec2(image.size),
                gizmoPivot_, gizmoRotationPlaneNormal_, hitPoint)) {
                activeGizmoAxis_ = -1;
                return false;
            }
            const glm::vec3 startVector = hitPoint - gizmoPivot_;
            if (glm::dot(startVector, startVector) < 1e-8f) {
                activeGizmoAxis_ = -1;
                return false;
            }
            gizmoRotationStartVector_ = glm::normalize(startVector);
        }
        return true;
    }

    if (activeGizmoAxis_ >= 0) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const ProjectDocument::NodeEditState previous(object);
            applyGizmoDelta(object, view, glm::vec2(image.size), localMouse);
            input->noteNodeEdit(object, previous);
        }
        else {
            activeGizmoAxis_ = -1;
        }
        return true;
    }
    return hoveredAxis >= 0;
}

void EditorUI::drawVolumes(RenderFrameOptions& options, const RenderedFrame& frame, const EditorPresentation& presentation) {
    ImGui::SetNextWindowSize(ImVec2(420.f, 520.f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Volumes", &showVolumes_)) {
        ImGui::End();
        return;
    }
    auto& volumes = options.volumeProfiles;
    ImGui::InputText("Profile file", volumePath_, sizeof(volumePath_));
    if (ImGui::Button("Load profiles")) {
        std::ifstream input(std::filesystem::u8path(volumePath_), std::ios::binary);
        if (readVolumeProfiles(input, volumes)) {
            selectedVolume_ = 0;
            volumeFileStatus_ = "Profiles loaded";
        } else {
            volumeFileStatus_ = "Could not load profiles";
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Save profiles")) {
        const auto path = std::filesystem::u8path(volumePath_);
        std::ostringstream data;
        if (path.empty() || !writeVolumeProfiles(data, volumes)) {
            volumeFileStatus_ = "Provide a valid profile path and settings";
        } else {
            auto temporary = path;
            temporary += ".tmp-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
            std::ofstream output(temporary, std::ios::binary);
            output << data.str();
            output.close();
            std::error_code error;
            if (output) std::filesystem::rename(temporary, path, error);
            volumeFileStatus_ = output && !error ? "Profiles saved" : "Could not save profiles";
            if (!output || error) {
                std::error_code ignored;
                std::filesystem::remove(temporary, ignored);
            }
        }
    }
    if (!volumeFileStatus_.empty()) ImGui::TextUnformatted(volumeFileStatus_.c_str());
    if (ImGui::Button("Add volume")) {
        VolumeProfile added;
        added.name += " " + std::to_string(volumes.size() + 1);
        captureVolumeProfile(added, options);
        volumes.push_back(std::move(added));
        selectedVolume_ = volumes.size() - 1;
    }
    if (!volumes.empty()) {
        selectedVolume_ = (std::min)(selectedVolume_, volumes.size() - 1);
        if (ImGui::BeginCombo("Volume", volumes[selectedVolume_].name.c_str())) {
            for (std::size_t i = 0; i < volumes.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::Selectable(volumes[i].name.c_str(), i == selectedVolume_)) selectedVolume_ = i;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        auto& volume = volumes[selectedVolume_];
        char name[129]{};
        volume.name.copy(name, sizeof(name) - 1);
        if (ImGui::InputText("Name", name, sizeof(name))) volume.name = name;
        ImGui::Checkbox("Enabled", &volume.enabled);
        ImGui::SameLine();
        ImGui::Checkbox("Global", &volume.global);
        ImGui::DragInt("Priority", &volume.priority);
        ImGui::SliderFloat("Weight", &volume.weight, 0.f, 1.f);
        if (!volume.global) {
            ImGui::DragFloat3("Center (m)", &volume.center.x, .05f);
            ImGui::DragFloat("Radius (m)", &volume.radius, .05f, .01f, 10000.f);
            ImGui::DragFloat("Falloff (m)", &volume.falloff, .05f, 0.f, volume.radius);
        }
        if (ImGui::Button("Capture scene and display settings")) captureVolumeProfile(volume, options);
        const auto mode = [](const char* label, VolumeOverride& overrideMode) {
            int choice = static_cast<int>(overrideMode);
            if (ImGui::Combo(label, &choice, "Inherit\0Blend\0Bypass\0")) overrideMode = static_cast<VolumeOverride>(choice);
        };
        mode("Fog", volume.fog.mode);
        mode("Auto Exposure", volume.exposure.mode);
        mode("Tone Curve and Dither", volume.tone.mode);
        mode("Scene Grade", volume.grade.mode);
        mode("Depth of Field", volume.depthOfField.mode);
        mode("Display Lens", volume.lens.mode);
        if (ImGui::Button("Remove volume")) volumes.erase(volumes.begin() + selectedVolume_);
    }
    if (frame.color) {
        ImGui::Separator();
        ImGui::Text("Fog  %s", sceneFogStatusText(frame.sceneFog));
        if (presentation.content == EditorDisplayContent::Scene) {
            ImGui::Text("Exposure  %s", exposureStatusText(frame.exposure));
            if (frame.appliedToneCurve)
                ImGui::Text("Tone curve  %s", *frame.appliedToneCurve == ToneCurve::Filmic ? "Filmic" : "Exponential");
            ImGui::Text("Grade  %s", sceneGradeStatusText(frame.sceneGrade));
            ImGui::Text("Depth of field  %s", depthOfFieldStatusText(frame.depthOfField));
            ImGui::Text("Lens  %s", frame.displayLensApplied ? "active" : "bypassed");
        } else {
            switch (presentation.content) {
            case EditorDisplayContent::FroxelSlice:
                if (frame.froxelFog.debugSlice) ImGui::Text("Presented fog slice  %u", *frame.froxelFog.debugSlice);
                else ImGui::TextUnformatted("Presented fog slice");
                break;
            case EditorDisplayContent::TemporalDiagnostic: ImGui::TextUnformatted("Presented temporal diagnostic"); break;
            case EditorDisplayContent::None: ImGui::TextUnformatted("No image presented"); break;
            default: break;
            }
            ImGui::TextUnformatted("Scene display stages bypassed");
        }
        ImGui::Text("Output dither  %s", presentation.dither ? "active" : "bypassed");
    }
    ImGui::End();
}

void EditorUI::selectNode(const Scene& scene, std::uint64_t id, bool materialFirst) {
    const auto* node = scene.findNode(id);
    if (selectionSceneId_ && selectionSceneId_ != scene.getInstanceId()) {
        auto* dialog = ImGuiFileDialog::Instance();
        if (dialog->IsOpened()) dialog->Close();
        openModelDialog_ = false;
    }
    selectionSceneId_ = scene.getInstanceId();
    selectedNodeId_ = node ? id : 0;
    selectedMeshSlot_.reset();
    if (node && node->getMeshes().size() == 1) selectedMeshSlot_ = node->getMeshes().front()->slotId();
    selectedFace_.reset();
    activeGizmoAxis_ = -1;
    materialFirst_ = materialFirst;
}

void EditorUI::interact(Scene& scene, ProjectDocument& document, const PresentedViewport* previous, bool cameraIsLooking) {
    const auto& io = ImGui::GetIO();
    if (!previous || cameraIsLooking || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
        activeGizmoAxis_ = -1;
        return;
    }
    if (!io.WantCaptureKeyboard) {
        if (ImGui::IsKeyPressed(ImGuiKey_Q)) gizmoOperation_ = GizmoOperation::Select;
        if (ImGui::IsKeyPressed(ImGuiKey_W)) gizmoOperation_ = GizmoOperation::Translate;
        if (ImGui::IsKeyPressed(ImGuiKey_E)) gizmoOperation_ = GizmoOperation::Rotate;
        if (ImGui::IsKeyPressed(ImGuiKey_R)) gizmoOperation_ = GizmoOperation::Scale;
    }

    const auto& image = previous->layout.image;
    const glm::vec2 mouse(io.MousePos.x, io.MousePos.y);
    // 捕获中的拖动允许移出原矩形，但不能在面板、弹窗或图像边缘发起新手势。
    if (activeGizmoAxis_ < 0 && (io.WantCaptureMouse || !image.contains(mouse))) return;
    auto* selected = selectionSceneId_ == scene.getInstanceId() ? scene.findNode(selectedNodeId_) : nullptr;
    auto* mesh = selected && selectedMeshSlot_ ? selected->findMesh(*selectedMeshSlot_) : nullptr;
    if (!scene.isVisibleInHierarchy(selected)) activeGizmoAxis_ = -1;
    else if (transformGizmo(*selected, scene.visibleWorldBounds(*selected, mesh), previous->camera, image, &document)) return;
    if (io.WantCaptureMouse || !ImGui::IsMouseClicked(ImGuiMouseButton_Left) || !image.contains(mouse)) return;

    // screenRay 接受连续坐标，不先量化到像素中心，也不使用 TAAU 内部目标尺寸。
    const auto hit = scene.pickViewport(previous->camera, mouse - glm::vec2(image.origin), glm::vec2(image.size));
    selectionSceneId_ = scene.getInstanceId();
    selectedNodeId_ = hit ? hit->node : 0;
    selectedMeshSlot_.reset();
    selectedFace_.reset();
    if (!hit) return;
    selectedMeshSlot_ = hit->slot;
    auto* object = scene.findNode(hit->node);
    auto* target = object ? object->findMesh(hit->slot) : nullptr;
    if (target && hit->hasFace) {
        selectedFace_ = hit->face;
        faceTarget_ = MeshTarget::capture(scene, *object, *target);
        faceRange_ = target->range;
        faceLod_ = target->lod;
    }
}

void EditorUI::draw(Renderer& renderer, Scene& scene, AssetManager& assetManager,
    const RenderedFrame& frame, const EditorPresentation& presentation,
    RenderFrameOptions& frameOptions, ModelImportAction& modelAction, ProjectDocument& document,
    MaterialTextures& textures, const MaterialTextureAction& textureAction, EditorWindowControls* windowControls,
    ProjectInteraction* project) {
    auto& history = document.history();
    if (frameOptions.screenSpaceReflection.measureTrace) {
        reflectionSample_ = ReflectionSample{renderer.readLastScreenSpaceReflectionMetrics(), frame.screenSpaceReflectionApplied};
        frameOptions.screenSpaceReflection.measureTrace = false;
    }
    // 诊断画面和镜头重采样不再与场景投影对齐，视口工具共用这一呈现条件。
    const bool presented = presentation.content != EditorDisplayContent::None;
    const bool scenePresented = presentation.content == EditorDisplayContent::Scene;
    const bool viewportToolsEnabled = scenePresented && !frame.displayLensRemapsCoordinates;
    const auto sceneSamples = frame.color ? frame.sceneSamples : 0;
    const auto sampleFallback = frame.sceneSampleFallback;

    const auto sceneId = scene.getInstanceId();
    SceneNode* selectedObject = sceneId == selectionSceneId_ ? scene.findNode(selectedNodeId_) : nullptr;
    Mesh* selectedMesh = selectedObject && selectedMeshSlot_ ? selectedObject->findMesh(*selectedMeshSlot_) : nullptr;

    const auto rememberFace = [&] {
        if (!selectedFace_ || !selectedObject || !selectedMesh) return;
        faceTarget_ = MeshTarget::capture(scene, *selectedObject, *selectedMesh);
        faceRange_ = selectedMesh->range;
        faceLod_ = selectedMesh->lod;
    };

    const auto& image = presentation.layout.image;
    const auto checkFace = [&] {
        if (selectedFace_ && (!selectedMesh || faceTarget_.resolve(scene) != selectedMesh ||
            faceLod_ != selectedMesh->lod || faceRange_ != selectedMesh->range)) selectedFace_.reset();
    };
    checkFace();
    if (showDemoWindow_) ImGui::ShowDemoWindow(&showDemoWindow_);

    const auto drawMaterial = [&] {
        if (!selectedMesh || !ImGui::CollapsingHeader("Material", ImGuiTreeNodeFlags_DefaultOpen)) return;
        const auto material = selectedMesh->resolvedMaterial();
        if (material.shadingModel == ShadingModel::Toon && material.toonOutlineWidth > 0.f &&
            !material.isTransparent() && frame.sceneSamples > 1)
            ImGui::TextDisabled("Toon outline requires single-sample scene depth");
        if (inspector_.draw(scene, *selectedMesh, history, scenePresented, &textures))
            frameOptions.resetMotionHistory = true;
    };
    const auto submitProject = [&](ProjectActionKind kind, std::string value = {}) {
        if (project && !project->action) project->action = ProjectAction{kind, project->generation, std::move(value)};
    };
    const auto& layout = presentation.layout;
    const auto beginPanel = [](const char* name, WorkspaceRect rect) {
        ImGui::SetNextWindowPos({float(rect.origin.x), float(rect.origin.y)});
        ImGui::SetNextWindowSize({float(rect.size.x), float(rect.size.y)});
        return ImGui::Begin(name, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    };
    const auto hierarchy = [&] {
        if (ImGui::CollapsingHeader("Scene Hierarchy", ImGuiTreeNodeFlags_DefaultOpen)) {
            for (const auto& object : scene.getRootChildren()) {
                drawHierarchyNode(*object, selectedObject, selectedMesh);
            }
        }

    };
    const auto gizmo = [&] {
        if (presented && !viewportToolsEnabled) {
            ImGui::TextWrapped(scenePresented ? "Viewport tools paused during lens preview."
                : "Viewport tools paused during diagnostic preview.");
        }
        if (ImGui::RadioButton("Select (Q)", gizmoOperation_ == GizmoOperation::Select)) gizmoOperation_ = GizmoOperation::Select;
        ImGui::SameLine();
        if (ImGui::RadioButton("Move (W)", gizmoOperation_ == GizmoOperation::Translate)) gizmoOperation_ = GizmoOperation::Translate;
        ImGui::SameLine();
        if (ImGui::RadioButton("Rotate (E)", gizmoOperation_ == GizmoOperation::Rotate)) gizmoOperation_ = GizmoOperation::Rotate;
        ImGui::SameLine();
        if (ImGui::RadioButton("Scale (R)", gizmoOperation_ == GizmoOperation::Scale)) gizmoOperation_ = GizmoOperation::Scale;

    };
    if (project) beginPanel("Workspace header", layout.header);
    else {
        ImGui::SetNextWindowSize(ImVec2(400, 300), ImGuiCond_FirstUseEver);
        ImGui::Begin("Render Engine Editor");
    }
    // 与选图和模型对话框共用同一选择器。文档操作期间不能保留待发布的异步修改。
    auto* dialog = ImGuiFileDialog::Instance();
    const bool pending = modelAction.busy || modelAction.retry || !modelAction.selectedPath.empty() || textures.busy();
    const auto chooseSaveProject = [&] {
        IGFD::FileDialogConfig config;
        config.path = assetManager.resolvePath(".");
        config.fileName = "scene.renderproj";
        config.flags = ImGuiFileDialogFlags_ConfirmOverwrite | ImGuiFileDialogFlags_Modal;
        dialog->OpenDialog("SaveProject", "Save meshes, materials and model instances", ".renderproj", config);
    };
    if (project && project->chooseSavePath && !dialog->IsOpened()) chooseSaveProject();
    if (dialog->Display("SaveProject")) {
        if (!pending && dialog->IsOk()) {
            if (project) submitProject(ProjectActionKind::Save, dialog->GetFilePathName());
            else document.save(dialog->GetFilePathName());
        } else if (project && project->chooseSavePath) {
            submitProject(ProjectActionKind::Cancel);
        }
        dialog->Close();
    }
    if (dialog->Display("OpenProject")) {
        if (!pending && dialog->IsOk()) {
            if (project) submitProject(ProjectActionKind::Open, dialog->GetFilePathName());
            else if (document.open(dialog->GetFilePathName())) frameOptions.resetMotionHistory = true;
        }
        dialog->Close();
    }
    if (project && project->confirmLeave) ImGui::OpenPopup("Unsaved project");
    if (project && ImGui::BeginPopupModal("Unsaved project", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Save changes before leaving this project?");
        if (!project->canSave)
            ImGui::TextDisabled("Finish pending uploads or resolve unsupported node edits before saving.");
        ImGui::BeginDisabled(!project->canSave);
        if (ImGui::Button("Save")) {
            submitProject(ProjectActionKind::SaveBeforeLeaving);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Discard")) {
            submitProject(ProjectActionKind::Discard);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            submitProject(ProjectActionKind::Cancel);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    bool editorVisible = true;
    if (project) {
        ImGui::SetNextItemWidth(180);
        const auto active = std::find_if(project->scenes.begin(), project->scenes.end(),
            [&](const auto& choice) { return choice.id == project->sceneId; });
        if (active != project->scenes.end() && ImGui::BeginCombo("Scene", active->label.data())) {
            for (const auto& sceneChoice : project->scenes) {
                const bool selected = sceneChoice.id == project->sceneId;
                if (ImGui::Selectable(sceneChoice.label.data(), selected) && !selected)
                    submitProject(ProjectActionKind::SelectScene, std::string(sceneChoice.id));
                if (selected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::Text("%s%s", project->title.c_str(), document.hasUnsavedChanges() ? " *" : "");
        ImGui::End();
        beginPanel("Workspace tools", layout.toolbar);
        const bool compact = !layout.right.size.x;
        if (compact) {
            if (ImGui::Button("Panels")) compactOpen_ = !compactOpen_;
            ImGui::SameLine();
        }
        if (inspector_.drawHistory(scene, history)) frameOptions.resetMotionHistory = true;
        ImGui::SameLine();
        gizmo();
        ImGui::End();
        if (layout.left.size.x) {
            beginPanel("Workspace hierarchy", layout.left);
            hierarchy();
            ImGui::End();
        }
        if (layout.bottom.size.y) {
            beginPanel("Workspace assets", layout.bottom);
            ImGui::Text("Scene assets  |  %zu mesh nodes", scene.getMeshNodes().size());
            for (const auto* node : scene.getMeshNodes()) {
                ImGui::Text("%s  (%zu)", node->GetName().c_str(), node->getMeshes().size());
            }
            ImGui::End();
        }
        beginPanel("Workspace status", layout.status);
        const auto status = windowControls ? windowControls->applied : ViewerWindowStatus{"Viewer", "Window"};
        ImGui::Text("%.*s  |  %.*s  |  Scene %d x %d  |  Display %d x %d", int(status.backend.size()),
            status.backend.data(), int(status.presentMode.size()), status.presentMode.data(),
            frame.sceneExtent.x, frame.sceneExtent.y, frame.displayExtent.x, frame.displayExtent.y);
        ImGui::End();

        editorVisible = !compact || compactOpen_;
        if (editorVisible) {
            const WorkspaceRect temporary{image.origin, {(std::min)(320, image.size.x), image.size.y}};
            beginPanel("Render Engine Editor", compact ? temporary : layout.right);
            if (compact) hierarchy();
        }
    }
    if (editorVisible) {
        if (!project) gizmo();
        if (project) {
            if (selectedObject) {
                drawModelAnimation(scene, selectedObject->getId());
                if (selectedMesh) drawModelMorph(scene, selectedObject->getId(), *selectedMesh);
            }
        }
        if (materialFirst_ && selectedMesh) {
            ImGui::TextUnformatted(selectedMesh->name.c_str());
            drawMaterial();
        }
        ImGui::Checkbox("Volumes", &showVolumes_);
        ImGui::Checkbox("ImGui Demo", &showDemoWindow_);
        ImGui::Checkbox("Auxiliary Window", &showAuxiliaryWindow_);

        ImGui::Checkbox("Light Markers", &frameOptions.debugLightMarkers);
        if (windowControls && ImGui::CollapsingHeader("Window presentation")) {
            const auto& status = windowControls->applied;
            ImGui::Text("Window %d x %d logical", status.logicalSize.x, status.logicalSize.y);
            ImGui::Checkbox("VSync", &windowControls->requested.vsync);
            ImGui::SliderInt("Frame limit (FPS)", &windowControls->requested.frameLimit, 0,
                ViewerPresentationSettings::maximumFrameLimit, "%d", ImGuiSliderFlags_AlwaysClamp);
            if (windowControls->requested.frameLimit == 0) ImGui::TextDisabled("Frame limit off");
        }
        ImGui::ColorEdit3("Scene Clear Color", &frameOptions.clearColor.x);
        ImGui::SliderFloat("Exposure", &frameOptions.display.exposure, 0.1f, 5.0f, "%.2f");
        int toneCurve = static_cast<int>(frameOptions.display.toneCurve);
        if (ImGui::Combo("Tone Curve", &toneCurve, "Exponential\0Filmic\0")) {
            frameOptions.display.toneCurve = static_cast<ToneCurve>(toneCurve);
        }
        if (frameOptions.display.toneCurve == ToneCurve::Filmic)
            ImGui::DragFloat("Filmic White Point", &frameOptions.display.filmicWhitePoint, .05f, .1f, 128.f, "%.2f");
        ImGui::Checkbox("Display Dither", &frameOptions.display.dither);
        auto& grade = frameOptions.display.grade;
        ImGui::Checkbox("Scene Grade", &grade.enabled);
        if (grade.enabled) {
            ImGui::DragFloat3("White Balance RGB", &grade.whiteBalance.x, .01f, .25f, 4.f, "%.2f");
            ImGui::DragFloat("Grade Contrast", &grade.contrast, .01f, .25f, 2.f, "%.2f");
            ImGui::DragFloat3("Shadows (EV)", &grade.shadows.x, .01f, -4.f, 4.f, "%.2f");
            ImGui::DragFloat3("Midtones (EV)", &grade.midtones.x, .01f, -4.f, 4.f, "%.2f");
            ImGui::DragFloat3("Highlights (EV)", &grade.highlights.x, .01f, -4.f, 4.f, "%.2f");
            if (frame.color) ImGui::TextUnformatted(sceneGradeStatusText(frame.sceneGrade));
        }
        auto& dof = frameOptions.depthOfField;
        ImGui::Checkbox("Depth of Field", &dof.enabled);
        if (dof.enabled) {
            ImGui::DragFloat("Focus (m)", &dof.focusMeters, .01f, .11f, 100.f, "%.2f");
            ImGui::DragFloat("F-number", &dof.fNumber, .02f, .5f, 32.f, "%.2f");
            ImGui::DragFloat("Sensor Height (mm)", &dof.sensorHeightMm, .1f, 4.f, 80.f, "%.1f");
            ImGui::SliderFloat("CoC Radius Limit (px)", &dof.maxRadiusPixels, .5f, 28.f, "%.1f");
            if (frame.color) ImGui::TextUnformatted(depthOfFieldStatusText(frame.depthOfField));
        }
        auto& lens = frameOptions.display.lens;
        ImGui::Checkbox("Display Lens", &lens.enabled);
        if (lens.enabled) {
            ImGui::SliderFloat("Vignette", &lens.vignette, 0.f, 1.f, "%.2f");
            ImGui::SliderFloat("Vignette Radius", &lens.vignetteRadius, 0.f, 4.f, "%.2f");
            ImGui::SliderFloat("Lens Distortion", &lens.distortion, -.25f, .25f, "%.3f");
            ImGui::SliderFloat("Chromatic Aberration", &lens.chromaticAberration, 0.f, .1f, "%.3f");
            ImGui::SliderFloat("Lens Zoom", &lens.zoom, 1.f, 2.f, "%.2f");
            ImGui::SliderFloat("Film Grain", &lens.grain, 0.f, .25f, "%.3f");
            if (frame.displayColor) ImGui::TextUnformatted(frame.displayLensApplied ? "Display lens active" : "Display lens bypassed");
        }
        auto& autoExposure = frameOptions.display.autoExposure;
        ImGui::Checkbox("Auto Exposure", &autoExposure.enabled);
        if (autoExposure.enabled) {
            ImGui::SliderFloat2("Meter Percentiles", &autoExposure.includedPercentiles.x, 0.f, 1.f, "%.2f");
            ImGui::SliderFloat2("Exposure Limits (EV)", &autoExposure.exposureEv.x, -16.f, 16.f, "%.2f");
            ImGui::DragFloat("Brighten (s)", &autoExposure.brightenSeconds, .01f, 0.f, 10.f, "%.2f");
            ImGui::DragFloat("Darken (s)", &autoExposure.darkenSeconds, .01f, 0.f, 10.f, "%.2f");
            if (frame.color) ImGui::TextUnformatted(exposureStatusText(frame.exposure));
        }
        ImGui::SliderFloat("Render scale", &frameOptions.renderScale, .25f, 1.f, "%.2f");
        if (frame.color) {
            ImGui::Text("Scene %d x %d | Display %d x %d",
                frame.sceneExtent.x, frame.sceneExtent.y, frame.displayExtent.x, frame.displayExtent.y);
        }
        auto& dynamic = frameOptions.dynamicResolution;
        ImGui::Checkbox("Dynamic resolution", &dynamic.enabled);
        if (dynamic.enabled) {
            ImGui::SliderFloat("Minimum scale", &dynamic.minimumScale, .25f, 1.f, "%.2f");
            ImGui::SliderFloat("GPU budget (ms)", &dynamic.targetGpuMs, .1f, 50.f, "%.2f");
        }
        if (presented && frame.dynamicResolution.enabled) {
            const auto& status = frame.dynamicResolution;
            if (status.meanGpuMs) ImGui::Text("GPU %.2f ms | target scale %.4f", *status.meanGpuMs, status.targetScale);
            else if (status.gpuTimingAvailable) ImGui::Text("Waiting for GPU time | target %.4f", status.targetScale);
            else ImGui::TextDisabled("GPU timer unavailable | fixed scale %.2f", status.targetScale);
        }
        int antiAliasing = 0;
        if (frameOptions.display.antiAliasing == DisplayAntiAliasing::FXAA)
            antiAliasing = frameOptions.display.fxaaQuality == FxaaQuality::Low ? 1 : 2;
        if (frameOptions.display.antiAliasing == DisplayAntiAliasing::SMAA) antiAliasing = 3;
        if (ImGui::Combo("Display anti-aliasing", &antiAliasing, "None\0FXAA Low\0FXAA High\0SMAA 1x\0")) {
            const DisplayAntiAliasing modes[]{DisplayAntiAliasing::None, DisplayAntiAliasing::FXAA,
                DisplayAntiAliasing::FXAA, DisplayAntiAliasing::SMAA};
            frameOptions.display.antiAliasing = modes[antiAliasing];
            frameOptions.display.fxaaQuality = antiAliasing == 1 ? FxaaQuality::Low : FxaaQuality::High;
        }
        if (frameOptions.display.antiAliasing == DisplayAntiAliasing::SMAA) {
            int view = static_cast<int>(frameOptions.display.smaaView);
            if (ImGui::Combo("SMAA view", &view, "Final\0Edges\0Weights\0"))
                frameOptions.display.smaaView = static_cast<SmaaView>(view);
        }
        // 下拉框修改下一帧的请求，本帧仍显示与本帧请求对应的结果。
        int upscaler = static_cast<int>(frameOptions.requestedUpscaler());
        if (ImGui::Combo("Upscaler", &upscaler, "Spatial\0Native TAA\0TAAU\0FSR\0DLSS\0XeSS\0")) {
            frameOptions.nativeTaa = false;
            frameOptions.upscaler = static_cast<UpscalerMode>(upscaler);
        }
        if (presented) {
            if (frame.requestedUpscaler == frame.appliedUpscaler) {
                ImGui::Text("Frame upscaler: %s", upscalerModeText(frame.appliedUpscaler));
            } else {
                ImGui::Text("Frame upscaler: %s -> %s", upscalerModeText(frame.requestedUpscaler), upscalerModeText(frame.appliedUpscaler));
            }
            if (frame.requestedUpscalerAvailability != UpscalerAvailability::Available)
                ImGui::TextDisabled("%s", upscalerAvailabilityText(frame.requestedUpscalerAvailability));
            if (frame.upscalerFallback != UpscalerFallback::None)
                ImGui::TextDisabled("%s", upscalerFallbackText(frame.upscalerFallback));
        }
        if (frameOptions.requestsTemporalReconstruction()) {
            int mode = static_cast<int>(frameOptions.temporalDebug);
            if (ImGui::Combo("Temporal view", &mode, "Final\0Jitter only\0Velocity\0Reprojection\0Rejection\0Clip difference\0History weight\0"))
                frameOptions.temporalDebug = static_cast<TemporalDebugView>(mode);
        }
        const auto frameSampleRequest = frameOptions.sceneSamples;
        int requestedSamples = frameSampleRequest == 4 ? 2 : (frameSampleRequest == 2 ? 1 : 0);
        if (ImGui::Combo("Scene MSAA", &requestedSamples, "1x\0" "2x\0" "4x\0")) {
            frameOptions.sceneSamples = 1u << requestedSamples;
        }
        if (sceneSamples) {
            ImGui::Text("Frame MSAA: requested %ux, active %ux", frameSampleRequest, sceneSamples);
            if (sampleFallback != SceneSampleFallback::None)
                ImGui::Text("MSAA fallback: %s", sceneSampleFallbackText(sampleFallback));
        }

        if (ImGui::CollapsingHeader("Render Statistics")) {
            const RenderStats& stats = renderer.getRenderStats();
            ImGui::Text("Submitted: %u", stats.submittedItems);
            ImGui::Text("Visible: %u", stats.visibleItems);
            for (const auto& issue : stats.missingUVs) ImGui::TextWrapped("Missing UV  %s", issue.c_str());
            ImGui::Text("Culled: %u", stats.culledItems);
            ImGui::Text("Invalid Bounds: %u", stats.invalidBoundsItems);
            ImGui::Text("Shadow / Opaque / Transparent: %u / %u / %u",
                stats.shadowItems, stats.opaqueItems, stats.transparentItems);
            ImGui::Text("Visible Triangles: %llu", static_cast<unsigned long long>(stats.visibleTriangles));
        }

        if (ImGui::CollapsingHeader("Local Lighting")) {
            constexpr const char* modes[]{"Automatic", "Fixed", "Clustered"};
            auto requested = static_cast<int>(frameOptions.localLighting.mode);
            if (ImGui::Combo("Local Lights", &requested, modes, IM_ARRAYSIZE(modes))) {
                frameOptions.localLighting.mode = static_cast<LocalLightingMode>(requested);
                clusterLightSample_.reset();
            }
            if (ImGui::InputScalar("Cluster Index Capacity", ImGuiDataType_U32, &frameOptions.localLighting.indexCapacity))
                clusterLightSample_.reset();
            if (frame.color) {
                const auto& lights = frame.localLights;
                ImGui::Text("Applied: %s", modes[static_cast<int>(lights.applied)]);
                ImGui::Text("Clustered / fixed draws: %zu / %zu", lights.clusteredDraws, lights.fixedDraws);
                ImGui::Text("Clipped points / spots: %zu / %zu", lights.clippedPointLights, lights.clippedSpotLights);
                constexpr const char* fallback[]{"", "No local lights", "Device capability unavailable", "Cluster shader unavailable",
                    "Cluster grid unavailable", "Cluster buffer binding unavailable"};
                if (lights.fallback != LocalLightingFallback::None)
                    ImGui::TextUnformatted(fallback[static_cast<int>(lights.fallback)]);
                if (lights.clusterDimensions.x) {
                    ImGui::Text("Grid: %u x %u x %u | Capacity: %u", lights.clusterDimensions.x, lights.clusterDimensions.y,
                        lights.clusterDimensions.z, lights.indexCapacity);
                    if (ImGui::Button("Read Cluster Counts")) clusterLightSample_ = renderer.readLastClusterLightMetrics();
                    if (clusterLightSample_) {
                        const auto& metrics = *clusterLightSample_;
                        ImGui::Text("Sampled requested / written / overflow: %u / %u / %u", metrics.requestedIndices,
                            metrics.writtenIndices, metrics.overflowIndices);
                        ImGui::Text("Sampled peak lights per cluster: %u", metrics.maxLightsInCluster);
                    }
                } else clusterLightSample_.reset();
            }
        }

        if (ImGui::CollapsingHeader("Screen Space AO")) {
            auto& ao = frameOptions.screenSpaceAo;
            ImGui::Checkbox("Enable AO", &ao.enabled);
            if (ao.enabled) {
                int algorithm = static_cast<int>(ao.algorithm);
                if (ImGui::Combo("Algorithm", &algorithm, "SSAO\0GTAO\0")) ao.algorithm = static_cast<ScreenSpaceAoAlgorithm>(algorithm);
                ImGui::SliderFloat("Radius (world units)", &ao.radius, .01f, 12.f, "%.2f", ImGuiSliderFlags_Logarithmic);
                ImGui::SliderFloat("Occlusion Strength", &ao.strength, 0.f, 4.f);
                if (frame.color) {
                    if (frame.ambientOcclusionHalf && frame.appliedScreenSpaceAo)
                        ImGui::Text("%s active at %u x %u", screenSpaceAoAlgorithmText(*frame.appliedScreenSpaceAo),
                            frame.ambientOcclusionHalf->width(), frame.ambientOcclusionHalf->height());
                    else if (frame.sceneSamples > 1) ImGui::TextUnformatted("AO requires single-sample scene depth");
                    else ImGui::TextUnformatted("AO unavailable for this frame");
                }
            }
        }

        if (ImGui::CollapsingHeader("Screen Space Reflections")) {
            auto& reflections = frameOptions.screenSpaceReflection;
            ImGui::Checkbox("Enable SSR", &reflections.enabled);
            ImGui::Checkbox("Export SSR Trace", &reflections.exportTrace);
            if (ImGui::Button("Measure SSR Hits")) reflections.measureTrace = true;
            if (reflectionSample_) {
                const auto& counts = reflectionSample_->counts;
                if (!counts) ImGui::TextUnformatted("SSR measurement unavailable");
                else if (const auto eligible = counts->eligiblePixels(); eligible > 0) {
                    ImGui::Text("Sample hit rate: %.1f%% (%u / %u)",
                        100.0 * counts->hitPixels / eligible, counts->hitPixels, eligible);
                    ImGui::Text(reflectionSample_->composited ? "Sample probe fallback: %u" : "Sample trace misses: %u", counts->missedPixels);
                } else ImGui::TextUnformatted("Sample has no eligible opaque pixels");
            }
            if (reflections.enabled || reflections.exportTrace) {
                ImGui::SliderFloat("Max Distance (world units)", &reflections.maxDistance, .1f, 80.f, "%.2f", ImGuiSliderFlags_Logarithmic);
                ImGui::SliderFloat("Hit Thickness (world units)", &reflections.thickness, .001f, 2.f, "%.3f", ImGuiSliderFlags_Logarithmic);
                ImGui::SliderFloat("Roughness Limit", &reflections.roughnessLimit, .05f, 1.f);
                if (frame.color && reflections.enabled) ImGui::TextUnformatted(frame.screenSpaceReflectionApplied ?
                    "SSR composition active" : "Using probe lighting");
                if (frame.color && reflections.exportTrace) {
                    if (const auto* trace = frame.screenSpaceReflectionTrace)
                        ImGui::Text("Trace: %u x %u", trace->width(), trace->height());
                    else ImGui::TextUnformatted("Trace unavailable for this frame");
                }
            }
        }

        if (ImGui::CollapsingHeader("Scene Fog")) {
            auto& fog = frameOptions.analyticFog;
            auto& volume = frameOptions.froxelFog;
            ImGui::Checkbox("Enable Analytic Fog", &fog.enabled);
            ImGui::Checkbox("Enable Froxel Fog", &volume.enabled);
            if (volume.enabled) {
                ImGui::InputScalar("Tile Size (px)", ImGuiDataType_U32, &volume.tileSize);
                ImGui::InputScalar("Depth Slices", ImGuiDataType_U32, &volume.depthSlices);
                int fogDebugView = static_cast<int>(volume.debugView);
                if (ImGui::Combo("Fog Slice View", &fogDebugView, "Scene\0Density\0Source\0Scattering\0Transmittance\0")) {
                    volume.debugView = static_cast<FroxelDebugView>(fogDebugView);
                }
                if (volume.debugView != FroxelDebugView::None) {
                    ImGui::InputScalar("Fog Slice Index", ImGuiDataType_U32, &volume.debugSlice);
                    if (frame.froxelFog.debugSlice)
                        ImGui::Text("Showing fog slice %u", *frame.froxelFog.debugSlice);
                    else if (frame.color)
                        ImGui::TextUnformatted("Fog slice unavailable");
                }
                ImGui::Checkbox("Fog GPU Timings", &volume.measureGpu);
                if (volume.measureGpu && frame.color) {
                    const auto& samples = frame.froxelFog.gpu;
                    if (!samples.available) ImGui::TextUnformatted("Fog GPU timestamps unavailable");
                    for (std::size_t stage = 0; stage < samples.stages.size(); ++stage) {
                        if (const auto& sample = samples.stages[stage]) {
                            ImGui::Text("%s %.3f ms (%llu frames ago)", froxelGpuStageText(static_cast<FroxelGpuStage>(stage)),
                                sample->milliseconds, static_cast<unsigned long long>(sample->framesAgo));
                        }
                    }
                }
                ImGui::Checkbox("Directional Scattering", &volume.directionalLighting.enabled);
                if (volume.directionalLighting.enabled) {
                    ImGui::ColorEdit3("Global Scattering Albedo", &volume.directionalLighting.scatteringAlbedo.x, ImGuiColorEditFlags_Float);
                    ImGui::SliderFloat("Anisotropy", &volume.directionalLighting.anisotropy, -.95f, .95f);
                    if (frame.color) ImGui::TextUnformatted(froxelDirectionalLightingText(frame.froxelFog.directionalLighting));
                    if (frame.froxelFog.directionalShadowProjections)
                        ImGui::Text("Shadow Projections %u", frame.froxelFog.directionalShadowProjections);
                }
                ImGui::Checkbox("Fog History", &volume.temporal.enabled);
                if (volume.temporal.enabled) {
                    ImGui::Checkbox("Subcell Jitter", &volume.temporal.jitter);
                    ImGui::SliderFloat("Fog History Feedback", &volume.temporal.feedback, 0.f, .98f);
                    if (frame.color) ImGui::TextUnformatted(froxelTemporalStatusText(frame.froxelFog.temporal));
                }
                ImGui::Checkbox("Local Light Scattering", &volume.localLighting.enabled);
                if (volume.localLighting.enabled) {
                    ImGui::InputScalar("Lights per Voxel", ImGuiDataType_U32, &volume.localLighting.maxLightsPerVoxel);
                    ImGui::InputScalar("Shadowed Lights per Voxel", ImGuiDataType_U32, &volume.localLighting.maxShadowedLightsPerVoxel);
                    ImGui::ColorEdit3("Local Light Albedo", &volume.localLighting.scatteringAlbedo.x, ImGuiColorEditFlags_Float);
                    ImGui::SliderFloat("Local Light Anisotropy", &volume.localLighting.anisotropy, -.95f, .95f);
                    if (frame.color) {
                        ImGui::TextUnformatted(froxelLocalLightingText(frame.froxelFog.localLighting));
                        if (frame.froxelFog.localShadowProjections)
                            ImGui::Text("Local Fog Shadow Projections: %u", frame.froxelFog.localShadowProjections);
                    }
                }
            }
            if (fog.enabled || volume.enabled) {
                ImGui::ColorEdit3("Fog Color (linear)", &fog.color.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                ImGui::DragFloat("Extinction (m^-1)", &fog.extinction, .005f, 0.f, 5.f, "%.3f");
                ImGui::DragFloat("Reference Height (m)", &fog.referenceHeight, .1f);
                ImGui::DragFloat("Height Falloff (m^-1)", &fog.heightFalloff, .005f, 0.f, 5.f, "%.3f");
                ImGui::DragFloat("Max Distance (m)##fog", &fog.maxDistance, .1f, .01f, 1000.f, "%.2f");
                if (frame.color) {
                    ImGui::TextUnformatted(sceneFogStatusText(frame.sceneFog));
                    if (frame.transparentFogDraws) ImGui::Text("Fogged Transparent Draws: %u", frame.transparentFogDraws);
                }
                if (frame.froxelFog.fallback != FroxelFogFallback::None)
                    ImGui::TextUnformatted(froxelFogFallbackText(frame.froxelFog.fallback));
                if (frame.sceneFog == SceneFogStatus::Froxel) {
                    const auto grid = frame.froxelFog.extent;
                    ImGui::Text("Grid %u x %u x %u, %.2f MiB", grid.x, grid.y, grid.z, frame.froxelFog.imageBytes / (1024.0 * 1024.0));
                    if (frame.froxelFog.localMediaCount > 0)
                        ImGui::Text("Local media %u, tile references %u", frame.froxelFog.localMediaCount, frame.froxelFog.localTileReferences);
                }
            }
        }

        if (ImGui::CollapsingHeader("Shader System")) {
            const ShaderLibraryStats stats = assetManager.getShaderLibrary().getStats();
            ImGui::Text("Techniques: %llu", static_cast<unsigned long long>(stats.techniqueCount));
            ImGui::Text("Programs / Variants: %llu / %llu",
                static_cast<unsigned long long>(stats.programCount),
                static_cast<unsigned long long>(stats.variantCount));
            ImGui::Text("Reload Success / Failed: %llu / %llu",
                static_cast<unsigned long long>(stats.successfulReloads),
                static_cast<unsigned long long>(stats.failedReloads));
            if (ImGui::Button("Reload Shaders", ImVec2(160, 26))) assetManager.getShaderLibrary().requestReload();
        }

        if (ImGui::CollapsingHeader("RenderGraph")) {
            const RenderGraph::Stats& stats = renderer.getLastRenderGraphStats();
            ImGui::Text("Passes: %llu", static_cast<unsigned long long>(stats.passCount));
            ImGui::Text("Skipped / Failed: %llu / %llu",
                static_cast<unsigned long long>(stats.skippedPassCount),
                static_cast<unsigned long long>(stats.failedPassCount));
            ImGui::Text("Resources (Imported / Transient): %llu (%llu / %llu)",
                static_cast<unsigned long long>(stats.resourceCount),
                static_cast<unsigned long long>(stats.importedResourceCount),
                static_cast<unsigned long long>(stats.transientResourceCount));
            const RenderTargetPool::Stats& poolStats = renderer.getRenderTargetPoolStats();
            ImGui::Text("Transient Pool: %llu targets, %llu in use, reuse %llu / acquire %llu",
                static_cast<unsigned long long>(poolStats.totalTargets),
                static_cast<unsigned long long>(poolStats.inUseTargets),
                static_cast<unsigned long long>(poolStats.reuseCount),
                static_cast<unsigned long long>(poolStats.acquireCount));
            constexpr double bytesPerMiB = 1024.0 * 1024.0;
            ImGui::Text("Estimated pool attachments (MiB)");
            ImGui::Text("In use %.2f  |  Peak in use %.2f  |  Allocated %.2f",
                poolStats.estimatedInUseBytes / bytesPerMiB, poolStats.peakEstimatedInUseBytes / bytesPerMiB,
                poolStats.estimatedBytes / bytesPerMiB);
        }

        const auto pushActionButtonStyle = []() {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1.0f, 0.4f, 0.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.4f, 0.15f, 0.15f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.8f, 0.15f, 0.0f, 1.0f));
        };

        pushActionButtonStyle();
        if (modelAction.busy) modelAction.cancel = ImGui::Button("Cancel Import", ImVec2(160, 30));
        else if (ImGui::Button("Load Model", ImVec2(160, 30))) openModelDialog_ = true;
        ImGui::PopStyleColor(3);
        if (!modelAction.status.empty()) ImGui::TextUnformatted(modelAction.status.c_str());
        if (modelAction.retryable) modelAction.retry = ImGui::Button("Retry Import");
        if (openModelDialog_) {
            IGFD::FileDialogConfig config;
            config.path = assetManager.resolvePath("resources/objects");
            config.countSelectionMax = 1;
            ImGuiFileDialog::Instance()->OpenDialog("ChooseModelDlgKey", "Choose Model", ".obj,.fbx,.glb,.gltf,.dae", config);
            openModelDialog_ = false;
        }
        if (ImGuiFileDialog::Instance()->Display("ChooseModelDlgKey")) {
            if (ImGuiFileDialog::Instance()->IsOk()) modelAction.selectedPath = ImGuiFileDialog::Instance()->GetFilePathName();
            ImGuiFileDialog::Instance()->Close();
        }

        ImGui::BeginDisabled(pending || dialog->IsOpened());
        ImGui::BeginDisabled(document.hasUnstoredSceneEdits());
        if (ImGui::Button("Save project")) chooseSaveProject();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Open project")) {
            IGFD::FileDialogConfig config;
            config.path = assetManager.resolvePath(".");
            config.flags = ImGuiFileDialogFlags_Modal;
            dialog->OpenDialog("OpenProject", "Open meshes, materials and model instances", ".renderproj", config);
        }
        ImGui::EndDisabled();
        ImGui::TextDisabled("Project v2 saves mesh edits, materials and imported models");
        if (document.hasUnstoredSceneEdits())
            ImGui::TextWrapped("Unsaved node transforms or visibility. Project v2 cannot save these edits.");
        else if (document.hasUnsavedChanges())
            ImGui::TextUnformatted("Unsaved project changes");
        const auto fileStatus = project ? project->status : std::string_view(document.status());
        if (!fileStatus.empty()) ImGui::TextWrapped("%.*s", int(fileStatus.size()), fileStatus.data());

        pushActionButtonStyle();
        if (!project && inspector_.drawHistory(scene, history)) frameOptions.resetMotionHistory = true;
        ImGui::BeginDisabled(textures.busy());
        if (textureAction.target && textureAction.target->resolve(scene) && textureAction.label &&
            ImGui::Button(textureAction.label, ImVec2(160, 30)))
            textures.choose(scene, *textureAction.target, "map.baseColor");
        ImGui::EndDisabled();
        ImGui::PopStyleColor(3);
        if (!textures.status().empty()) ImGui::TextWrapped("%s", textures.status().c_str());
        if (textures.busy() && !textures.choosing() && ImGui::Button("Cancel image")) textures.cancel();
        if (textures.choosing() && !dialog->IsOpened()) {
            IGFD::FileDialogConfig config;
            config.path = assetManager.resolvePath("resources/textures");
            config.countSelectionMax = 1;
            dialog->OpenDialog("ChooseTextureDlgKey", "Choose Texture", ".png,.jpg,.jpeg,.bmp,.tga,.ppm", config);
        }
        if (dialog->Display("ChooseTextureDlgKey")) {
            if (dialog->IsOk()) textures.select(scene, dialog->GetFilePathName());
            else textures.cancel();
            dialog->Close();
        }

        if (!project) hierarchy();

        if (selectedObject) {
            ImGui::Separator();
            ImGui::Text("Selected Node: %s", selectedObject->GetName().c_str());
            bool visible = selectedObject->isVisibleSelf();
            if (ImGui::Checkbox("Visible", &visible)) {
                const ProjectDocument::NodeEditState previous(*selectedObject);
                selectedObject->setVisible(visible);
                document.noteNodeEdit(*selectedObject, previous);
            }
            ImGui::Text("Selected Mesh: %s", selectedMesh ? selectedMesh->name.c_str() : "None");
            if (!project) {
                drawModelAnimation(scene, selectedObject->getId());
                if (selectedMesh) drawModelMorph(scene, selectedObject->getId(), *selectedMesh);
            }
            // 载入、撤销和重做都可能切换当前级别，面板提交前须再次核对面号。
            checkFace();
            if (selectedMesh && ImGui::CollapsingHeader("Mesh", ImGuiTreeNodeFlags_DefaultOpen)) {
                const auto previousFace = selectedFace_;
                if (meshInspector_.draw(scene, *selectedMesh, history, assetManager, selectedFace_))
                    frameOptions.resetMotionHistory = true;
                if (previousFace != selectedFace_) rememberFace();
            }
            if (!materialFirst_) drawMaterial();
            if (ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen)) {
                Transform& transform = selectedObject->getTransform();
                auto position = transform.localPosition();
                auto rotation = transform.localRotation();
                auto scale = transform.localScale();
                const ProjectDocument::NodeEditState previous(*selectedObject);
                bool changed = false;
                if (ImGui::DragFloat3("Position", &position.x, 0.05f)) {
                    transform.setLocalPosition(position);
                    changed = true;
                }
                if (ImGui::DragFloat3("Rotation", &rotation.x, 0.5f)) {
                    transform.setLocalRotation(rotation);
                    changed = true;
                }
                if (ImGui::DragFloat3("Scale", &scale.x, 0.05f, 0.01f, 100.0f)) {
                    transform.setLocalScale(scale);
                    changed = true;
                }
                if (changed) document.noteNodeEdit(*selectedObject, previous);
            }
        }

        ImGui::Text("Post-processing");
        auto selectedLens = resolvePostProcess(frameOptions).lensEffect;
        const char* lensLabel = "";
        const auto selectEffect = [&](const char* label, PostProcessEffect effect) {
            const bool selected = selectedLens == effect;
            if (ImGui::RadioButton(label, selected) && !selected) {
                frameOptions.effect = effect;
                selectedLens = effect;
            }
            if (selectedLens == effect) lensLabel = label;
        };
        selectEffect("Origin", PostProcessEffect::None); ImGui::SameLine();
        selectEffect("Radial", PostProcessEffect::RadialBlur); ImGui::SameLine();
        selectEffect("Afterimage", PostProcessEffect::Afterimage); ImGui::SameLine();
        selectEffect("Cartoon", PostProcessEffect::Cartoon); ImGui::SameLine();
        selectEffect("Ripple", PostProcessEffect::Ripple);
        selectEffect("Shutter Blur", PostProcessEffect::ShutterBlur);
        const bool afterimageBlocked = frameOptions.requestsTemporalReconstruction() && selectedLens == PostProcessEffect::Afterimage;
        bool shutterBlocked = false;
        if (afterimageBlocked) ImGui::TextDisabled("Afterimage is bypassed during temporal reconstruction.");
        if (selectedLens == PostProcessEffect::ShutterBlur) {
            auto& shutter = frameOptions.shutterBlur;
            ImGui::SliderFloat("Shutter (s)", &shutter.shutterSeconds, 0.f, 1.f / 15.f, "%.4f");
            ImGui::SliderFloat("Max radius (px)", &shutter.maxRadiusPx, 0.f, 128.f, "%.1f");
            // 请求摘要使用控件刚写入的设置；上方 Frame MSAA 显示上一次渲染结果。
            const bool requestedGrid = frameOptions.sceneSamples == 1 && !frameOptions.requestsTemporalReconstruction() &&
                !frameOptions.useHaltonJitter && frameOptions.jitterPixels == glm::vec2(0.f);
            shutterBlocked = !requestedGrid || !shutter.enabled();
            if (!requestedGrid) ImGui::TextDisabled("Request an unjittered 1x scene for Shutter Blur.");
            else if (!shutter.enabled()) ImGui::TextDisabled("Set positive exposure and radius for Shutter Blur.");
        }
        bool bloomEnabled = resolvePostProcess(frameOptions).bloomEnabled;
        if (ImGui::Checkbox("Bloom", &bloomEnabled)) frameOptions.bloom.enabled = bloomEnabled;
        if (bloomEnabled) {
            auto& bloom = frameOptions.bloom;
            ImGui::SliderFloat("Bloom intensity", &bloom.intensity, 0.0f, 4.0f, "%.2f");
            int source = bloom.source == BloomSource::SceneHighlights ? 1 : 0;
            if (ImGui::Combo("Bloom source", &source, "Emissive mask\0Scene highlights\0")) {
                bloom.source = source ? BloomSource::SceneHighlights : BloomSource::EmissiveMask;
            }
            if (bloom.source == BloomSource::SceneHighlights) {
                ImGui::DragFloat("Luminance threshold", &bloom.highlights.threshold, .05f, 0.0f, FLT_MAX);
                ImGui::DragFloat("Knee half-width (capped at threshold)", &bloom.highlights.knee, .05f, 0.0f, FLT_MAX);
            }
        }
        if (selectedLens == PostProcessEffect::RadialBlur) {
            ImGui::SliderFloat2("Radial center UV", &frameOptions.radialBlur.centerUV.x, 0.0f, 1.0f, "%.2f");
            ImGui::SliderFloat("Radial strength", &frameOptions.radialBlur.strength, 0.0f, 1.0f, "%.2f");
            auto& filter = frameOptions.radialBlur.pixelFilter;
            ImGui::Checkbox("Pixel filter", &filter.enabled);
            if (filter.enabled) {
                ImGui::DragFloat("Inner radius (px)", &filter.innerRadiusPx, 1.0f, 0.0f, FLT_MAX, "%.1f");
                ImGui::DragFloat("Outer radius (px)", &filter.outerRadiusPx, 1.0f, 0.0f, FLT_MAX, "%.1f");
                ImGui::DragFloat("Max length (px)", &filter.maxLengthPx, 1.0f, 0.0f, FLT_MAX, "%.1f");
                ImGui::SliderFloat("Source weight", &filter.sourceWeight, 0.0f, 1.0f, "%.2f");
                constexpr RadialSampleCount counts[]{RadialSampleCount::Four, RadialSampleCount::Ten, RadialSampleCount::Sixteen};
                int index = filter.samples == counts[0] ? 0 : filter.samples == counts[2] ? 2 : 1;
                if (ImGui::Combo("Radial taps", &index, "4\0" "10\0" "16\0")) filter.samples = counts[index];
            }
        }
        if (selectedLens == PostProcessEffect::Ripple) {
            auto& ripple = frameOptions.pixelRipple;
            ImGui::Checkbox("Pixel ripple", &ripple.enabled);
            if (ripple.enabled) {
                ImGui::SliderFloat2("Wave center UV", &ripple.centerUV.x, 0.0f, 1.0f);
                ImGui::DragFloat("Amplitude (px)", &ripple.amplitudePx, .1f, 0.0f, FLT_MAX);
                ImGui::DragFloat("Wavelength (px)", &ripple.wavelengthPx, .5f, 1.0f, FLT_MAX);
                ImGui::DragFloat("Wave speed (px/s)", &ripple.speedPxPerSecond, 1.0f, 0.0f, FLT_MAX);
                ImGui::DragFloat("Wave radius (px)", &ripple.radiusPx, 1.0f, 0.0f, FLT_MAX);
                if (ImGui::Button("Restart wave")) ripple.startTimeSeconds = frameOptions.time;
            }
        }
        const auto stages = resolvePostProcess(frameOptions);
        const bool hasLens = stages.lensEffect != PostProcessEffect::None && !afterimageBlocked && !shutterBlocked;
        ImGui::Text("Requested HDR: Scene%s%s%s", stages.bloomIntensity > 0.0f ? " -> Bloom" : "",
            hasLens ? " -> " : "", hasLens ? lensLabel : "");
        ImGui::Text("%.3f ms/frame (%.1f FPS)", 1000.0f / ImGui::GetIO().Framerate, ImGui::GetIO().Framerate);
    }
    if (editorVisible) ImGui::End();

    const auto nodeId = selectedObject ? selectedObject->getId() : 0;
    if (sceneId != selectionSceneId_ || nodeId != selectedNodeId_) activeGizmoAxis_ = -1;
    selectionSceneId_ = sceneId;
    selectedNodeId_ = nodeId;
    selectedMeshSlot_.reset();
    if (selectedMesh) selectedMeshSlot_ = selectedMesh->slotId();
    checkFace();
    if (viewportToolsEnabled && scene.isVisibleInHierarchy(selectedObject)) {
        const ImVec2 start(float(image.origin.x), float(image.origin.y));
        const ImVec2 end(start.x + image.size.x, start.y + image.size.y);
        auto* foreground = ImGui::GetForegroundDrawList();
        foreground->PushClipRect(start, end, true);
        transformGizmo(*selectedObject, scene.visibleWorldBounds(*selectedObject, selectedMesh), frame.view, image, nullptr);
        foreground->PopClipRect();
        if (selectedFace_ && selectedMesh->visible) {
            auto* background = ImGui::GetBackgroundDrawList();
            background->PushClipRect(start, end, true);
            drawSelectedFace(*selectedObject, *selectedMesh, *selectedFace_, frame.view, image);
            background->PopClipRect();
        }
    }

    if (showVolumes_) drawVolumes(frameOptions, frame, presentation);
    if (showAuxiliaryWindow_) {
        ImGui::Begin("Auxiliary Window", &showAuxiliaryWindow_);
        ImGui::Text("Editor tool window.");
        ImGui::End();
    }
}

} // 命名空间 realtimerenderingengine 结束
