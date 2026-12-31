#include "WorkbenchText.h"
#include "InspectorLayout.h"
#include "LightingInspector.h"
#include "WorkspaceDock.h"
#include "EditorPanels.h"
#include "WorkbenchInput.h"
#include <Application/ProjectAnimation.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuiFileDialog.h>

#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Scene/Mesh.h>
#include <Engine/Assets/Material.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Renderer/Renderer.h>

#include <glm/gtc/matrix_inverse.hpp>
#include <unordered_map>

#include <array>
#include <cstdio>
#include <cmath>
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
    if (index && (!mesh || target.resolve(scene) != mesh || lod != mesh->lod() || range != mesh->range)) index.reset();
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
        face_.lod = target->lod();
        if (selection_.locked() == selection_.primary()) lockedFace_ = face_;
    }
}

// 只在一次 draw 期间借用宿主对象。面板共用当前选择，跨帧仅保留稳定 ID。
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
            ui.windowControls);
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
    case Panel::Profiler: drawProfiler(ui); break;
    case Panel::Graph: drawGraph(ui); break;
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
