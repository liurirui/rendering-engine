#include "EditorUI.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include <ImGuiFileDialog.h>

#include <Engine/Base/AssetManager.h>
#include <Engine/Base/Camera.h>
#include <Engine/Base/Mesh.h>
#include <Engine/Base/Material.h>
#include <Engine/Base/Scene.h>
#include <Engine/Renderer/RenderQueue.h>
#include <Engine/Renderer/Renderer.h>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/matrix_inverse.hpp>

#include <array>
#include <cmath>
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
    {{ glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f) }}, // X normal: YZ plane
    {{ glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(1.0f, 0.0f, 0.0f) }}, // Y normal: ZX plane
    {{ glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f) }}  // Z normal: XY plane
}};

bool projectWorldPoint(const glm::vec3& worldPoint, const glm::mat4& viewProjection,
    int viewportWidth, int viewportHeight, ImVec2& screenPoint) {
    const glm::vec4 clip = viewProjection * glm::vec4(worldPoint, 1.0f);
    if (clip.w <= 1e-5f) return false;
    const glm::vec3 ndc = glm::vec3(clip) / clip.w;
    screenPoint.x = (ndc.x * 0.5f + 0.5f) * static_cast<float>(viewportWidth);
    screenPoint.y = (1.0f - (ndc.y * 0.5f + 0.5f)) * static_cast<float>(viewportHeight);
    return true;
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

glm::vec3 mouseRayDirection(const Camera& camera, float mouseX, float mouseY, int viewportWidth, int viewportHeight) {
    const float ndcX = 2.0f * mouseX / static_cast<float>(viewportWidth) - 1.0f;
    const float ndcY = 1.0f - 2.0f * mouseY / static_cast<float>(viewportHeight);
    const glm::mat4 projection = glm::perspective(glm::radians(camera.Zoom),
        static_cast<float>(viewportWidth) / static_cast<float>(viewportHeight), 0.1f, 1000.0f);
    const glm::mat4 inverseViewProjection = glm::inverse(projection * camera.GetViewMatrix());
    const glm::vec4 nearPoint = inverseViewProjection * glm::vec4(ndcX, ndcY, -1.0f, 1.0f);
    const glm::vec4 farPoint = inverseViewProjection * glm::vec4(ndcX, ndcY, 1.0f, 1.0f);
    return glm::normalize(glm::vec3(farPoint) / farPoint.w - glm::vec3(nearPoint) / nearPoint.w);
}

bool intersectMouseRayPlane(const Camera& camera, const glm::vec2& mousePosition,
    int viewportWidth, int viewportHeight, const glm::vec3& planePoint,
    const glm::vec3& planeNormal, glm::vec3& intersection) {
    const glm::vec3 rayDirection = mouseRayDirection(camera, mousePosition.x, mousePosition.y,
        viewportWidth, viewportHeight);
    const float denominator = glm::dot(planeNormal, rayDirection);
    // 相机几乎沿旋转平面观察时，求交距离不稳定；保留上一帧角度即可。
    if (glm::abs(denominator) < 1e-5f) return false;
    const float distance = glm::dot(planePoint - camera.Position, planeNormal) / denominator;
    if (distance < 0.0f) return false;
    intersection = camera.Position + rayDirection * distance;
    return true;
}

void appendObjectBounds(const GameObject* object, Bounds& result) {
    if (!object || !object->GetTransform()) return;
    for (const Mesh* mesh : object->getMeshes()) {
        if (!mesh || !mesh->localBounds.isValid()) continue;
        const Bounds worldBounds = mesh->localBounds.transformed(object->GetTransform()->worldMaterix);
        result.encapsulate(worldBounds.min);
        result.encapsulate(worldBounds.max);
    }
    for (const GameObject* child : object->getChildren()) {
        appendObjectBounds(child, result);
    }
}

void drawSelectionOutline(ImDrawList* drawList, const glm::mat4& viewProjection,
    int viewportWidth, int viewportHeight, const GameObject* object, const Mesh* mesh) {
    if (!object || !object->GetTransform()) return;
    Bounds bounds;
    if (mesh && mesh->localBounds.isValid()) {
        bounds = mesh->localBounds.transformed(object->GetTransform()->worldMaterix);
    }
    else {
        appendObjectBounds(object, bounds);
    }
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
        visible[index] = projectWorldPoint(corners[index], viewProjection, viewportWidth, viewportHeight, projected[index]);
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

} // namespace

bool EditorUI::initialize(GLFWwindow* window, const char* glslVersion) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    ImGui::StyleColorsDark();

    if (!ImGui_ImplGlfw_InitForOpenGL(window, true) || !ImGui_ImplOpenGL3_Init(glslVersion)) {
        ImGui::DestroyContext();
        return false;
    }
    initialized_ = true;
    return true;
}

void EditorUI::beginFrame() {
    if (!initialized_) return;
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
}

void EditorUI::drawHierarchyNode(GameObject* object) {
    if (!object) {
        return;
    }

    const bool hasChildren = !object->getChildren().empty() || !object->getMeshes().empty();
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth;
    if (!hasChildren) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (selectedObject_ == object && !selectedMesh_) flags |= ImGuiTreeNodeFlags_Selected;

    const std::string name = object->GetName().empty() ? "GameObject" : object->GetName();
    ImGui::PushID(object);
    const bool isOpen = ImGui::TreeNodeEx(name.c_str(), flags);
    if (ImGui::IsItemClicked()) {
        // 节点选择与网格选择是两种层级：选节点不会暗中替换为第一个 Mesh。
        selectedObject_ = object;
        selectedMesh_ = nullptr;
    }

    if (isOpen && hasChildren) {
        for (size_t index = 0; index < object->getMeshes().size(); ++index) {
            Mesh* mesh = object->getMeshes()[index];
            if (!mesh) continue;
            const std::string meshName = mesh->name.empty() ? "Mesh " + std::to_string(index) : mesh->name;
            ImGui::PushID(mesh);
            if (ImGui::Selectable(meshName.c_str(), selectedObject_ == object && selectedMesh_ == mesh)) {
                selectedObject_ = object;
                selectedMesh_ = mesh;
            }
            ImGui::PopID();
        }
        for (GameObject* child : object->getChildren()) {
            drawHierarchyNode(child);
        }
        ImGui::TreePop();
    }
    ImGui::PopID();
}

void EditorUI::applyGizmoDelta(const Camera& camera, int viewportWidth, int viewportHeight,
    const glm::vec2& mousePosition) {
    if (!selectedObject_ || activeGizmoAxis_ < 0 || activeGizmoAxis_ > 3) {
        return;
    }

    Transform* transform = selectedObject_->GetTransform();
    if (!transform) return;

    const glm::vec2 pixelDelta = mousePosition - gizmoDragStartMouse_;
    const float axisPixels = glm::dot(pixelDelta, gizmoDragAxisScreen_);
    if (gizmoOperation_ == GizmoOperation::Scale && activeGizmoAxis_ == 3) {
        const float uniformFactor = glm::max(0.01f, 1.0f + axisPixels * 0.01f);
        transform->localScale = gizmoDragStartScale_ * uniformFactor;
        transform->SetDirty();
        return;
    }
    if (gizmoOperation_ == GizmoOperation::Translate) {
        const glm::vec3 worldDelta = gizmoAxisWorld_ * (axisPixels * gizmoWorldPerPixel_);
        glm::vec3 localDelta = worldDelta;
        if (selectedObject_->getParent() && selectedObject_->getParent()->GetTransform()) {
            const glm::mat4 parentInverse = glm::inverse(selectedObject_->getParent()->GetTransform()->worldMaterix);
            localDelta = glm::vec3(parentInverse * glm::vec4(worldDelta, 0.0f));
        }
        transform->localPosition = gizmoDragStartPosition_ + localDelta;
    }
    else if (gizmoOperation_ == GizmoOperation::Rotate) {
        glm::vec3 hitPoint;
        if (!intersectMouseRayPlane(camera, mousePosition, viewportWidth, viewportHeight,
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
        transform->localRotation = gizmoDragStartRotation_;
        transform->localRotation[activeGizmoAxis_] += glm::degrees(angleRadians);
    }
    else if (gizmoOperation_ == GizmoOperation::Scale) {
        transform->localScale = gizmoDragStartScale_;
        transform->localScale[activeGizmoAxis_] = glm::max(0.01f,
            gizmoDragStartScale_[activeGizmoAxis_] + axisPixels * gizmoWorldPerPixel_);
    }
    transform->SetDirty();
}

bool EditorUI::drawTransformGizmo(const Camera& camera, int viewportWidth, int viewportHeight) {
    if (!selectedObject_ || viewportWidth <= 0 || viewportHeight <= 0) return false;
    Transform* transform = selectedObject_->GetTransform();
    if (!transform) return false;

    const glm::mat4 projection = glm::perspective(glm::radians(camera.Zoom),
        static_cast<float>(viewportWidth) / static_cast<float>(viewportHeight), 0.1f, 1000.0f);
    const glm::mat4 viewProjection = projection * camera.GetViewMatrix();
    gizmoPivot_ = glm::vec3(transform->worldMaterix[3]);
    const float cameraDistance = glm::max(glm::length(camera.Position - gizmoPivot_), 0.25f);
    const float axisLength = cameraDistance * 0.16f;
    const float worldPerPixel = 2.0f * cameraDistance * std::tan(glm::radians(camera.Zoom) * 0.5f) /
        static_cast<float>(viewportHeight);

    ImDrawList* drawList = ImGui::GetForegroundDrawList();
    drawSelectionOutline(drawList, viewProjection, viewportWidth, viewportHeight, selectedObject_, selectedMesh_);
    if (gizmoOperation_ == GizmoOperation::Select) return false;

    ImVec2 pivotScreen;
    if (!projectWorldPoint(gizmoPivot_, viewProjection, viewportWidth, viewportHeight, pivotScreen)) return false;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    std::array<ImVec2, 3> endPoints;
    std::array<glm::vec2, 3> dragDirections;
    std::array<std::vector<ImVec2>, 3> rotationRings;
    int hoveredAxis = -1;
    float nearestDistance = 10.0f;
    for (int axis = 0; axis < 3; ++axis) {
        if (!projectWorldPoint(gizmoPivot_ + kWorldAxes[axis] * axisLength, viewProjection,
            viewportWidth, viewportHeight, endPoints[axis])) continue;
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
                if (projectWorldPoint(ringPoint, viewProjection, viewportWidth, viewportHeight, screenPoint)) {
                    rotationRings[axis].push_back(screenPoint);
                }
            }
            distance = 10.0f;
            for (size_t point = 1; point < rotationRings[axis].size(); ++point) {
                distance = glm::min(distance, distanceToSegment(mouse, rotationRings[axis][point - 1], rotationRings[axis][point]));
            }
            ImVec2 dragPoint;
            if (projectWorldPoint(gizmoPivot_ + ringRadius * kRotationPlaneBases[axis][0], viewProjection,
                viewportWidth, viewportHeight, dragPoint)) {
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

    for (int axis = 0; axis < 3; ++axis) {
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

    const bool mouseAvailable = !ImGui::GetIO().WantCaptureMouse;
    if (activeGizmoAxis_ < 0 && hoveredAxis >= 0 && mouseAvailable &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        activeGizmoAxis_ = hoveredAxis;
        gizmoDragStartMouse_ = glm::vec2(mouse.x, mouse.y);
        const glm::vec2 projectedAxis = hoveredAxis == 3 ? glm::vec2(0.707f, -0.707f) : dragDirections[hoveredAxis];
        const float projectedAxisLength = glm::length(projectedAxis);
        gizmoDragAxisScreen_ = projectedAxisLength > 1e-4f ? projectedAxis / projectedAxisLength : glm::vec2(1.0f, 0.0f);
        gizmoAxisWorld_ = hoveredAxis == 3 ? glm::vec3(0.0f) : kWorldAxes[hoveredAxis];
        gizmoDragStartPosition_ = transform->localPosition;
        gizmoDragStartRotation_ = transform->localRotation;
        gizmoDragStartScale_ = transform->localScale;
        gizmoWorldPerPixel_ = worldPerPixel;
        if (gizmoOperation_ == GizmoOperation::Rotate) {
            gizmoRotationPlaneNormal_ = kWorldAxes[hoveredAxis];
            glm::vec3 hitPoint;
            if (!intersectMouseRayPlane(camera, gizmoDragStartMouse_, viewportWidth, viewportHeight,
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
            applyGizmoDelta(camera, viewportWidth, viewportHeight, glm::vec2(mouse.x, mouse.y));
        }
        else {
            activeGizmoAxis_ = -1;
        }
        return true;
    }
    return hoveredAxis >= 0;
}

void EditorUI::draw(Renderer& renderer, Scene& scene, AssetManager& assetManager,
    Camera& camera, int viewportWidth, int viewportHeight, bool cameraIsLooking,
    RenderFrameOptions& frameOptions, float& exposure,
    const MaterialTextureAction& textureAction) {
    if (!initialized_) return;

    // 当鼠标没有被 ImGui 控件占用时，点击场景背景即可进行 Bounds 拾取。
    ImGuiIO& io = ImGui::GetIO();
    // 右键相机观察模式独占 WASDQE；此时不能触发 Gizmo 的 Q/W/E/R 模式切换。
    if (!cameraIsLooking && !io.WantCaptureKeyboard) {
        if (ImGui::IsKeyPressed(ImGuiKey_Q)) gizmoOperation_ = GizmoOperation::Select;
        if (ImGui::IsKeyPressed(ImGuiKey_W)) gizmoOperation_ = GizmoOperation::Translate;
        if (ImGui::IsKeyPressed(ImGuiKey_E)) gizmoOperation_ = GizmoOperation::Rotate;
        if (ImGui::IsKeyPressed(ImGuiKey_R)) gizmoOperation_ = GizmoOperation::Scale;
    }

    const bool gizmoCapturedMouse = drawTransformGizmo(camera, viewportWidth, viewportHeight);
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.WantCaptureMouse && !gizmoCapturedMouse) {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        selectedObject_ = scene.pickObject(camera, mouse.x, mouse.y,
            viewportWidth, viewportHeight, &selectedMesh_);
    }

    if (showDemoWindow_) ImGui::ShowDemoWindow(&showDemoWindow_);

    ImGui::SetNextWindowSize(ImVec2(400, 300), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Render Engine Editor")) {
        ImGui::Checkbox("ImGui Demo", &showDemoWindow_);
        ImGui::Checkbox("Auxiliary Window", &showAuxiliaryWindow_);

        ImGui::Text("Gizmo");
        if (ImGui::RadioButton("Select (Q)", gizmoOperation_ == GizmoOperation::Select)) gizmoOperation_ = GizmoOperation::Select;
        ImGui::SameLine();
        if (ImGui::RadioButton("Move (W)", gizmoOperation_ == GizmoOperation::Translate)) gizmoOperation_ = GizmoOperation::Translate;
        ImGui::SameLine();
        if (ImGui::RadioButton("Rotate (E)", gizmoOperation_ == GizmoOperation::Rotate)) gizmoOperation_ = GizmoOperation::Rotate;
        ImGui::SameLine();
        if (ImGui::RadioButton("Scale (R)", gizmoOperation_ == GizmoOperation::Scale)) gizmoOperation_ = GizmoOperation::Scale;

        ImGui::Checkbox("Light Markers", &frameOptions.debugLightMarkers);
        ImGui::ColorEdit3("Scene Clear Color", &frameOptions.clearColor.x);
        ImGui::SliderFloat("Exposure", &exposure, 0.1f, 5.0f, "%.2f");

        if (ImGui::CollapsingHeader("Render Statistics")) {
            const RenderStats& stats = renderer.getRenderStats();
            ImGui::Text("Submitted: %u", stats.submittedItems);
            ImGui::Text("Visible: %u", stats.visibleItems);
            ImGui::Text("Culled: %u", stats.culledItems);
            ImGui::Text("Invalid Bounds: %u", stats.invalidBoundsItems);
            ImGui::Text("Shadow / Opaque / Transparent: %u / %u / %u",
                stats.shadowItems, stats.opaqueItems, stats.transparentItems);
            ImGui::Text("Visible Triangles: %llu", static_cast<unsigned long long>(stats.visibleTriangles));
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
            ImGui::Text("Dependency Edges: %llu", static_cast<unsigned long long>(stats.dependencyEdgeCount));
            ImGui::Text("Reordered / Cycles: %llu / %llu",
                static_cast<unsigned long long>(stats.reorderedPassCount),
                static_cast<unsigned long long>(stats.cycleCount));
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
        }

        const auto pushActionButtonStyle = []() {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1.0f, 0.4f, 0.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.4f, 0.15f, 0.15f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.8f, 0.15f, 0.0f, 1.0f));
        };

        pushActionButtonStyle();
        if (ImGui::Button("Load Model", ImVec2(160, 30))) openModelDialog_ = true;
        ImGui::PopStyleColor(3);
        if (openModelDialog_) {
            IGFD::FileDialogConfig config;
            config.path = assetManager.resolvePath("resources/objects");
            config.countSelectionMax = 1;
            ImGuiFileDialog::Instance()->OpenDialog("ChooseModelDlgKey", "Choose Model", ".obj,.fbx,.glb,.gltf,.dae", config);
            openModelDialog_ = false;
        }
        if (ImGuiFileDialog::Instance()->Display("ChooseModelDlgKey")) {
            if (ImGuiFileDialog::Instance()->IsOk()) scene.createModel(ImGuiFileDialog::Instance()->GetFilePathName());
            ImGuiFileDialog::Instance()->Close();
        }

        pushActionButtonStyle();
        if (textureAction.mesh && textureAction.label && ImGui::Button(textureAction.label, ImVec2(160, 30))) openTextureDialog_ = true;
        ImGui::PopStyleColor(3);
        if (openTextureDialog_) {
            IGFD::FileDialogConfig config;
            config.path = assetManager.resolvePath("resources/textures");
            config.countSelectionMax = 1;
            ImGuiFileDialog::Instance()->OpenDialog("ChooseTextureDlgKey", "Choose Texture", ".png,.jpg,.jpeg,.bmp", config);
            openTextureDialog_ = false;
        }
        if (ImGuiFileDialog::Instance()->Display("ChooseTextureDlgKey")) {
            if (textureAction.mesh && ImGuiFileDialog::Instance()->IsOk()) {
                auto texture = assetManager.loadTexture2D(ImGuiFileDialog::Instance()->GetFilePathName(), true);
                if (texture) textureAction.mesh->ensureMaterialInstance().material.setDiffuseMap(texture);
            }
            ImGuiFileDialog::Instance()->Close();
        }

        if (ImGui::CollapsingHeader("Scene Hierarchy", ImGuiTreeNodeFlags_DefaultOpen)) {
            for (GameObject* object : scene.getRootChildren()) {
                drawHierarchyNode(object);
            }
        }

        if (selectedObject_) {
            ImGui::Separator();
            ImGui::Text("Selected Object: %s", selectedObject_->GetName().c_str());
            ImGui::Text("Selected Mesh: %s", selectedMesh_ ? selectedMesh_->name.c_str() : "None");
            if (selectedMesh_ && selectedMesh_->materialAsset) {
                ImGui::Text("Material: %s", selectedMesh_->materialAsset->name.c_str());
            }
            if (selectedMesh_ && ImGui::CollapsingHeader("Material", ImGuiTreeNodeFlags_DefaultOpen)) {
                // 先编辑帧内副本；用户实际改变参数时才创建 MaterialInstance，不能直接写共享 Asset。
                Material editableMaterial = selectedMesh_->resolvedMaterial();
                bool materialChanged = false;
                materialChanged |= ImGui::ColorEdit3("Base Color", &editableMaterial.diffuseColor.x);
                materialChanged |= ImGui::ColorEdit3("Emissive Color", &editableMaterial.emissiveColor.x);
                materialChanged |= ImGui::SliderFloat("Metallic", &editableMaterial.metallic, 0.0f, 1.0f);
                materialChanged |= ImGui::SliderFloat("Roughness", &editableMaterial.roughness, 0.0f, 1.0f);
                int alphaMode = static_cast<int>(editableMaterial.alphaMode);
                if (ImGui::Combo("Alpha Mode", &alphaMode, "Auto\0Opaque\0Mask\0Blend\0")) {
                    editableMaterial.alphaMode = static_cast<MaterialAlphaMode>(alphaMode);
                    materialChanged = true;
                }
                if (editableMaterial.alphaMode == MaterialAlphaMode::Mask)
                    materialChanged |= ImGui::SliderFloat("Alpha Cutoff", &editableMaterial.alphaCutoff, 0.0f, 1.0f);
                materialChanged |= ImGui::Checkbox("Double Sided", &editableMaterial.doubleSided);
                materialChanged |= ImGui::SliderFloat("Opacity", &editableMaterial.opacity, 0.0f, 1.0f);

                if (materialChanged) {
                    selectedMesh_->ensureMaterialInstance().material = editableMaterial;
                }
                if (selectedMesh_->materialInstance) {
                    ImGui::TextUnformatted("Instance override active");
                    if (ImGui::Button("Reset Material to Asset")) {
                        selectedMesh_->resetMaterialInstance();
                    }
                }
                else {
                    ImGui::TextUnformatted("Using shared imported material");
                }
            }
            if (selectedObject_->GetTransform() && ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen)) {
                Transform* transform = selectedObject_->GetTransform();
                bool changed = false;
                changed |= ImGui::DragFloat3("Position", &transform->localPosition.x, 0.05f);
                changed |= ImGui::DragFloat3("Rotation", &transform->localRotation.x, 0.5f);
                changed |= ImGui::DragFloat3("Scale", &transform->localScale.x, 0.05f, 0.01f, 100.0f);
                if (changed) transform->SetDirty();
            }
        }

        ImGui::Text("Post-processing");
        const auto selectEffect = [&](const char* label, PostProcessEffect effect) {
            if (ImGui::RadioButton(label, frameOptions.effect == effect)) frameOptions.effect = effect;
        };
        selectEffect("Origin", PostProcessEffect::None); ImGui::SameLine();
        selectEffect("Bloom", PostProcessEffect::Bloom); ImGui::SameLine();
        selectEffect("Radial", PostProcessEffect::RadialBlur); ImGui::SameLine();
        selectEffect("Motion", PostProcessEffect::MotionBlur); ImGui::SameLine();
        selectEffect("Cartoon", PostProcessEffect::Cartoon); ImGui::SameLine();
        selectEffect("Ripple", PostProcessEffect::Ripple);
        ImGui::Text("%.3f ms/frame (%.1f FPS)", 1000.0f / ImGui::GetIO().Framerate, ImGui::GetIO().Framerate);
    }
    ImGui::End();

    if (showAuxiliaryWindow_) {
        ImGui::Begin("Auxiliary Window", &showAuxiliaryWindow_);
        ImGui::Text("Editor tool window.");
        ImGui::End();
    }
}

void EditorUI::render() {
    if (!initialized_) return;
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}

void EditorUI::shutdown() {
    if (!initialized_) return;
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    initialized_ = false;
}

} // namespace realtimerenderingengine
