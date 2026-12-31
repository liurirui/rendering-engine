#include "EditorUI.h"

#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Scene/Mesh.h>
#include <Engine/Scene/Scene.h>

#include <imgui.h>
#include <glm/gtc/constants.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace realtimerenderingengine {

namespace {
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
    const auto worldPivot = glm::vec3(object->getTransform().worldMatrix()[3]);
    ImVec2 pivot;
    if (!projectWorldPoint(worldPivot, viewProjection, image, pivot)) return false;
    const float axisLength = glm::max(glm::length(view.position - worldPivot), .25f) * .16f;
    GizmoPaths paths;
    projectGizmoPaths(paths, worldPivot, pivot, *axes, axisLength, gizmoOperation_, viewProjection, image);
    if (drawList) {
        drawGizmo(drawList, paths, pivot, gizmoOperation_, activeGizmoAxis_, uiScale);
        return false;
    }

    const ImVec2 mouse(pointerInput_.pointer.x, pointerInput_.pointer.y);
    const int hoveredAxis = hitGizmo(paths, pivot, gizmoOperation_, mouse, 10.f * uiScale);
    if (hoveredAxis < 0) return false;
    if (activeGizmoAxis_ >= 0 || !pointerInput_.leftPressed) return true;

    gizmoDragStartMouse_ = glm::vec2(mouse.x, mouse.y) - glm::vec2(image.origin);
    dragPivot_ = worldPivot;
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

void EditorUI::interactViewport(Scene& scene, ProjectDocument& document, const PresentedViewport& previous,
    const WorkbenchActions& actions) {
    if (activeGizmoAxis_ >= 0) {
        // 即使主选消失或移出了图像，原手势也必须在这里得到唯一终态。
        auto& transforms = document.transforms();
        const auto& image = previous.layout.image;
        transformRejected_ = !applyGizmoDelta(transforms, previous.camera, glm::vec2(image.size),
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
        box_->moved |= glm::distance(mouse, press.pointer) >= 4.f * previous.layout.uiScale;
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
    const auto& image = previous.layout.image;
    if (gizmoOperation_ != GizmoOperation::Select) {
        auto* selected = scene.findNode(selectedNodeId());
        // 命中只需要主选坐标轴。选框包围盒由实际绘制时计算。
        if (scene.isVisibleInHierarchy(selected) &&
            transformGizmo(scene, {}, previous.camera, image, previous.layout.uiScale, &document)) return;
    }

    // 按下即反馈点选。超过阈值改为框选，取消或叠加选择时使用按下前的集合。
    if (gizmoOperation_ == GizmoOperation::Select && pointerInput_.leftDown)
        box_ = BoxDrag{selection_, face_, lockedFace_, previous, pointerInput_};
    if (const auto id = lightIcons(scene, previous.camera, image, previous.layout.uiScale, false, mouse)) {
        choose(scene, {id}, scope);
        return;
    }
    // screenRay 接受连续坐标，不先量化到像素中心，也不使用 TAAU 内部目标尺寸。
    const auto hit = scene.pickViewport(previous.camera, mouse - glm::vec2(image.origin), glm::vec2(image.size));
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

void EditorUI::drawViewportOverlay(Scene& scene, Mesh* selectedMesh, const CameraView& view, const WorkspaceLayout& layout) {
    const auto* selectedObject = scene.findNode(selectedNodeId());
    const auto& image = layout.image;
    const auto& visible = layout.visible;
    const ImVec2 start(float(visible.origin.x), float(visible.origin.y));
    const ImVec2 end(start.x + visible.size.x, start.y + visible.size.y);
    auto* foreground = ImGui::GetForegroundDrawList();
    foreground->PushClipRect(start, end, true);
    lightIcons(scene, view, image, layout.uiScale, true);
    if (box_ && box_->moved) {
        const auto a = glm::min(box_->press.pointer, pointerInput_.pointer);
        const auto b = glm::max(box_->press.pointer, pointerInput_.pointer);
        foreground->AddRectFilled({a.x, a.y}, {b.x, b.y}, IM_COL32(65, 153, 244, 35));
        foreground->AddRect({a.x, a.y}, {b.x, b.y}, IM_COL32(94, 183, 255, 255));
    }
    for (auto item : selection_.items()) {
        const auto* other = scene.findNode(item.node);
        if (other == selectedObject || !scene.isVisibleInHierarchy(other)) continue;
        if (!item.slot) drawLightingExtent(*other, view, image);
        drawSelectionOutline(foreground, view.viewProjection(), image,
            scene.visibleWorldBounds(*other, item.mesh(scene)));
    }
    if (!scene.isVisibleInHierarchy(selectedObject)) {
        foreground->PopClipRect();
        return;
    }
    if (!selectedMesh) drawLightingExtent(*selectedObject, view, image);
    transformGizmo(scene, scene.visibleWorldBounds(*selectedObject, selectedMesh), view, image, layout.uiScale, nullptr);
    foreground->PopClipRect();
    if (selectedMesh && face_.index && selectedMesh->visible) {
        auto* background = ImGui::GetBackgroundDrawList();
        background->PushClipRect(start, end, true);
        drawSelectedFace(*selectedObject, *selectedMesh, *face_.index, view, image);
        background->PopClipRect();
    }
}

}
