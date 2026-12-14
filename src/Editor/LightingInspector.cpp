#include "LightingInspector.h"
#include "InspectorLayout.h"
#include "WorkbenchText.h"
#include <Base/Camera.h>
#include <Renderer/Renderer.h>
#include <algorithm>

namespace realtimerenderingengine {

std::optional<LightingState> lightingMenu(const CameraView& view, float width) {
    if (ImGui::Button(uiText("Add light or fog"), {width, 0.f})) ImGui::OpenPopup("LightingAdd");
    if (!ImGui::BeginPopup("LightingAdd")) return {};
    // 将新对象放在镜头前方 3 米，沿相机朝向投射。位置和方向都在世界空间。
    const auto forward = -glm::vec3(glm::transpose(view.view)[2]);
    LightingState state;
    state.position = view.position + forward * 3.f;
    const auto light = [&](const char* label, LightType type) {
        if (!ImGui::MenuItem(uiText(label))) return;
        auto& value = state.light.emplace();
        value.type = type;
        value.direction = forward;
        value.castShadows = type != LightType::Point;
        value.intensity = type == LightType::Direction ? 2.f : 8.f;
    };
    light("Point Light", LightType::Point);
    light("Spot Light", LightType::Spot);
    light("Directional Light", LightType::Direction);
    ImGui::Separator();
    const auto fog = [&](const char* label, FogMediumShape shape) {
        if (ImGui::MenuItem(uiText(label)))
            state.fog = FogMedium{shape, .6f, {.8f, .85f, .9f}, .5f, 2.f, FogDensityProfile{.5f, {}, .12f}};
    };
    fog("Box fog", FogMediumShape::Box);
    fog("Sphere fog", FogMediumShape::Sphere);
    ImGui::EndPopup();
    if (state.light || state.fog) return state;
    return {};
}

namespace {
bool scalar(const char* label, float& value, float step, float low, float high) {
    return ImGui::DragFloat(fieldLabel(uiText(label)).c_str(), &value, step, low, high, "%.3f", ImGuiSliderFlags_AlwaysClamp);
}

bool vector(const char* label, glm::vec3& value, float step, float low = 0.f, float high = 0.f) {
    // 无界向量沿用 ImGui 的 0/0 约定。AlwaysClamp 会同时开启 ClampZeroRange，导致变换跳到零。
    const auto flags = low < high ? ImGuiSliderFlags_AlwaysClamp : ImGuiSliderFlags_None;
    return ImGui::DragFloat3(fieldLabel(uiText(label)).c_str(), &value.x, step, low, high, "%.3f", flags);
}

bool lightFields(SceneLight& light) {
    const bool sun = light.type == LightType::Direction;
    const bool spot = light.type == LightType::Spot;
    ImGui::SeparatorText(uiText(sun ? "Directional Light" : spot ? "Spot Light" : "Point Light"));
    bool changed = ImGui::Checkbox(uiText("Light enabled"), &light.enabled);
    const bool physical = !sun && light.attenuationModel == LocalLightAttenuationModel::InverseSquare;
    changed |= scalar(physical ? "Intensity (cd)" : "Light intensity", light.intensity, .05f, 0.f, 100000.f);
    changed |= vector("Radiance color (linear)", light.color, .005f, 0.f, 100.f);
    if (sun || spot) changed |= vector("Local direction", light.direction, .01f);
    if (spot) {
        changed |= scalar("Inner angle (deg)", light.innerAngle, .1f, 0.f, light.outerAngle);
        changed |= scalar("Outer angle (deg)", light.outerAngle, .1f, (std::max)(.5f, light.innerAngle), 85.f);
    }
    if (!sun) {
        changed |= scalar("Light range (m)", light.range, .05f, .011f, 10000.f);
        bool inverse = physical;
        if (ImGui::Checkbox(uiText("Inverse square"), &inverse)) {
            light.attenuationModel = inverse ? LocalLightAttenuationModel::InverseSquare : LocalLightAttenuationModel::Legacy;
            changed = true;
        }
        if (!inverse) changed |= vector("Coefficients (constant, linear, quadratic)", light.attenuation, .005f, 0.f, 100.f);
    }
    changed |= ImGui::Checkbox(uiText("Cast light shadows"), &light.castShadows);
    if (sun) {
        if (light.castShadows) changed |= scalar("Shadow range (m)", light.directionalShadow.maxDistance, .1f, .2f, 10000.f);
        ImGui::TextWrapped("%s", uiText("Only the first active sun is used"));
    } else if (!spot && light.castShadows) {
        ImGui::TextWrapped("%s", uiText("Shadows use six tiles for point lights"));
    }
    return changed;
}

bool fogFields(FogMedium& fog, RenderFrameOptions& options, const RenderedFrame& frame) {
    ImGui::SeparatorText(uiText("Density profile"));
    if (frame.sceneFog != SceneFogStatus::Froxel) {
        ImGui::TextWrapped("%s", uiText("This scene has no active froxel fog"));
        if (ImGui::Button(uiText("Show fog in viewport"))) enableLocalFog(options);
    }
    bool sphere = fog.shape == FogMediumShape::Sphere;
    bool changed = ImGui::Checkbox(uiText("Sphere volume"), &sphere);
    if (changed) fog.shape = sphere ? FogMediumShape::Sphere : FogMediumShape::Box;
    changed |= scalar("Extinction (m^-1)", fog.extinction, .01f, 0.f, 65000.f);
    changed |= vector("Fog albedo", fog.scatteringAlbedo, .005f, 0.f, 1.f);
    if (!fog.profile && ImGui::Button(uiText("Convert legacy density"))) {
        fog.profile = FogDensityProfile{.25f, {}, 1.f};
        changed = true;
    }
    if (fog.profile) {
        changed |= scalar("Edge falloff", fog.profile->feather, .005f, 0.f, 1.f);
        changed |= scalar("Ambient input", fog.profile->ambient, .005f, 0.f, 1.f);
        changed |= vector("Flow (local units/s)", fog.profile->velocity, .005f);
    }
    changed |= scalar("Noise strength", fog.noiseStrength, .005f, 0.f, 1.f);
    changed |= scalar("Noise frequency", fog.noiseFrequency, .02f, 0.f, 1024.f);
    return changed;
}
}

bool lightingFields(LightingState& state, RenderFrameOptions& options, const RenderedFrame& frame) {
    bool changed = ImGui::Checkbox(uiText("Visible"), &state.visible);
    changed |= vector("Position", state.position, .02f);
    if (state.light) changed |= lightFields(*state.light);
    if (state.fog) changed |= fogFields(*state.fog, options, frame);
    changed |= vector("Rotation", state.rotation, .5f);
    changed |= vector(state.fog ? "Box half size / sphere radius" : "Scale", state.scale, .01f);
    ImGui::TextWrapped("%s", uiText("Drag to preview. Escape cancels the drag."));
    return changed;
}

}
