#include <algorithm>
#include "WorkbenchText.h"
#include "InspectorLayout.h"
#include "EditorUI.h"

#include <Engine/Assets/AssetManager.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Renderer/Volume/VolumeProfile.h>
#include <imgui.h>
#include <Engine/Scene/Scene.h>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace realtimerenderingengine {

namespace {
// 枚举值与显示顺序一一对应，翻译只改变每个选项的文字。
template<std::size_t N>
bool settingCombo(const char* label, int& index, const char* const (&items)[N]) {
    const char* captions[N];
    for (std::size_t i = 0; i < N; ++i) captions[i] = uiText(items[i]);
    return ImGui::Combo(fieldLabel(uiText(label)).c_str(), &index, captions, static_cast<int>(N));
}
}

void EditorUI::drawParticles(Scene& scene, ProjectDocument& document, const CameraView& view) {
    if (!ImGui::CollapsingHeader(uiText("Particle emitters"))) return;
    ImGui::Text(uiText("Live particles: %d"), int(scene.billboards() ? scene.billboards()->size() : 0));
    if (ImGui::Button(uiText("Add emitter"))) {
        const auto position = view.position - 5.f * glm::vec3(glm::transpose(view.view)[2]);
        const auto id = document.createEmitter(uiText("New emitter"), position);
        if (id) selectNode(scene, id);
        emitter_.rejected = !id;
    }
    if (emitter_.rejected) ImGui::TextWrapped("%s", uiText("Check ranges, alpha, atlas and total capacity (16384)."));
    ImGui::TextWrapped("%s", uiText("Choose a layer in the hierarchy to edit it."));
}

void EditorUI::drawEffectInspector(Scene& scene, ProjectDocument& document, SceneNode& node, bool pinned) {
    const auto id = node.getId();
    const auto* effect = document.nodeEffect(id);
    if (effect && node.isVisibleSelf() && !scene.isVisibleInHierarchy(&node))
        ImGui::TextWrapped("%s", uiText("Hidden by parent. Enable its group to preview."));
    if (effect && effect->emitter) {
        if (ImGui::CollapsingHeader(uiText("Particle emitters"), ImGuiTreeNodeFlags_DefaultOpen))
            drawEmitter(scene, document, id, *effect->emitter);
    } else if (effect) {
        ImGui::TextWrapped("%s", uiText("Global weather. Visibility controls the effect. Transform only moves children."));
        ImGui::PushID(std::to_string(id).c_str());
        if (editingWeather_ != id) weatherDraft_ = effect->controls;
        bool active = false, commit = false;
        const auto slider = [&](const char* label, float& value, float low, float high) {
            ImGui::SliderFloat(fieldLabel(uiText(label)).c_str(), &value, low, high, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            active |= ImGui::IsItemActive();
            commit |= ImGui::IsItemDeactivatedAfterEdit();
        };
        const bool particles = hasWeatherParticles(effect->weather);
        if (isSurfaceWeather(effect->weather)) {
            const bool rain = effect->weather == WeatherKind::WetGround;
            commit |= ImGui::Checkbox(uiText("Follow precipitation"), &weatherDraft_.automatic);
            slider(weatherDraft_.automatic ? "Coverage limit" : (rain ? "Ground wetness" : "Snow coverage"),
                weatherDraft_.strength, 0.f, 1.f);
            if (weatherDraft_.automatic) {
                slider("Build-up (s)", weatherDraft_.accumulationSeconds, .25f, 300.f);
                slider(rain ? "Drying (s)" : "Melting (s)", weatherDraft_.clearingSeconds, .25f, 600.f);
            }
            if (rain) {
                slider("Puddle amount", weatherDraft_.puddles, 0.f, 1.f);
                slider("Rain ripples", weatherDraft_.rippleStrength, 0.f, 2.f);
                commit |= ImGui::Checkbox(uiText("Request SSR while puddles remain"), &weatherDraft_.reflectPuddles);
            } else {
                slider("Snow slope (deg)", weatherDraft_.slopeDegrees, 5.f, 85.f);
            }
            ImGui::TextWrapped("%s", uiText("Hide this layer to clear it. Hide only falling particles for gradual clearing."));
        } else {
            slider(particles ? "Particle density" : "Weather strength", weatherDraft_.strength, 0.f, 2.f);
        }
        if (particles) {
            slider("Speed multiplier", weatherDraft_.speed, .1f, 3.f);
            slider("Size multiplier", weatherDraft_.size, .25f, 3.f);
        }
        editingWeather_ = active ? id : 0;
        if (ImGui::Button(uiText("Reset weather layer"))) {
            weatherDraft_ = {};
            commit = true;
        }
        if (commit) transformRejected_ = !document.editWeather(id, weatherDraft_);
        ImGui::PopID();
    }

    if (!document.isObjectRoot(id)) return;
    // 也列出包含直接效果的子组，让天气总组能逐项切换雨、雪和风。
    const auto layer = [&](const auto& child) { return document.nodeEffect(child->getId()) != nullptr; };
    bool first = true;
    for (const auto& child : node.getChildren()) {
        if (!layer(child) && !(document.isObjectRoot(child->getId()) &&
            std::any_of(child->getChildren().begin(), child->getChildren().end(), layer))) continue;
        if (first) ImGui::SeparatorText(uiText("Effect layers"));
        first = false;
        ImGui::PushID(child.get());
        bool visible = child->isVisibleSelf();
        if (ImGui::Checkbox("##visible", &visible))
            transformRejected_ = !document.transforms().setVisible(*child, visible);
        ImGui::SameLine();
        if (ImGui::Selectable(child->GetName().c_str(), false, pinned ? ImGuiSelectableFlags_Disabled : 0)) {
            selectNode(scene, child->getId());
            for (const auto* parent = &node; parent; parent = parent->getParent())
                revealParents_.insert(parent->getId());
        }
        ImGui::PopID();
    }
}

void EditorUI::drawEmitter(Scene& scene, ProjectDocument& document, SceneNode::Id id, const ParticleSource& source) {
    const auto reset = [&] {
        emitter_.scene = scene.getInstanceId();
        emitter_.node = id;
        emitter_.source = document.nodeEffect(id)->emitter;
        emitter_.value = source.settings;
        emitter_.rejected = false;
        std::snprintf(emitter_.atlas, sizeof(emitter_.atlas), "%s", source.settings.atlasPath.c_str());
    };
    if (emitter_.scene != scene.getInstanceId() || emitter_.node != id || emitter_.source.lock().get() != &source)
        reset();
    auto& e = emitter_.value;
    ImGui::PushID("emitter");
    const char* shapes[]{"Point", "Box", "Sphere", "Cone", "Ring"};
    const char* blends[]{"Alpha", "Additive"};
    const char* modes[]{"Camera facing", "Upright", "Along velocity", "Horizontal XZ"};
    int shape = int(e.shape), blend = int(e.blend), alignment = int(e.alignment);
    if (settingCombo("Emission shape", shape, shapes)) e.shape = EmissionShape(shape);
    if (settingCombo("Particle blend", blend, blends)) e.blend = BillboardBlend(blend);
    if (settingCombo("Alignment mode", alignment, modes)) e.alignment = BillboardAlignment(alignment);
    const auto field = [](const char* label) { return fieldLabel(uiText(label)); };
    if (e.shape == EmissionShape::Sphere || e.shape == EmissionShape::Box || e.shape == EmissionShape::Ring)
        ImGui::DragFloat3(field("Half extents").c_str(), &e.extent.x, .02f, 0.f, 1000.f);
    if (e.shape == EmissionShape::Cone)
        ImGui::SliderFloat(field("Half angle (deg)").c_str(), &e.coneDegrees, 0.f, 180.f);
    if (e.shape == EmissionShape::Ring) {
        int outlets = int(e.outlets);
        if (ImGui::SliderInt(field("Outlets (0 = continuous)").c_str(), &outlets, 0, 256))
            e.outlets = unsigned(outlets);
    }
    ImGui::DragFloat3(field(e.shape == EmissionShape::Ring ? "Tangent / up / radial" : "Initial velocity").c_str(), &e.velocity.x, .05f);
    ImGui::DragFloat3(field("Acceleration").c_str(), &e.gravity.x, .05f);
    ImGui::DragFloat(field("Particles per second").c_str(), &e.rate, 1.f, .01f, 16384.f);
    ImGui::DragFloat(field("Lifetime (s)").c_str(), &e.lifetime, .01f, .01f, 120.f);
    ImGui::DragFloat(field("Soft range (m)").c_str(), &e.softness, .01f, 0.f, 1000.f);
    ImGui::DragFloat(field("Spin (rad/s)").c_str(), &e.spin, .01f);
    ImGui::DragFloat2(field("Start size").c_str(), &e.startSize.x, .01f, 0.f, 1000.f);
    ImGui::DragFloat2(field("End size").c_str(), &e.endSize.x, .01f, 0.f, 1000.f);
    ImGui::DragFloat4(field("Start RGBA (linear)").c_str(), &e.startColor.x, .01f, 0.f, 1024.f);
    ImGui::DragFloat4(field("End RGBA (linear)").c_str(), &e.endColor.x, .01f, 0.f, 1024.f);
    ImGui::InputScalar(field("Random seed").c_str(), ImGuiDataType_U32, &e.seed);
    if (ImGui::InputText(field("Sprite atlas").c_str(), emitter_.atlas, sizeof(emitter_.atlas)))
        e.atlasPath = emitter_.atlas;
    if (!e.atlasPath.empty()) ImGui::InputInt2(field("Columns / rows").c_str(), &e.grid.x);
    else e.grid = glm::ivec2(1);

    if (ImGui::Button(uiText("Apply emitter")))
        emitter_.rejected = !document.editEmitter(id, e);
    sameLineIfFits(uiText("Revert draft"));
    if (ImGui::Button(uiText("Revert draft"))) reset();
    if (emitter_.rejected)
        ImGui::TextWrapped("%s", uiText("Check ranges, alpha, atlas and total capacity (16384)."));
    ImGui::PopID();
}

void EditorUI::drawVolumes(RenderFrameOptions& options, const RenderedFrame& frame, const EditorPresentation& presentation) {
    auto& volumes = options.volumeProfiles;
    ImGui::InputText(fieldLabel(uiText("Profile file")).c_str(), volumePath_, sizeof(volumePath_));
    if (ImGui::Button(uiText("Load profiles"))) {
        std::ifstream input(std::filesystem::u8path(volumePath_), std::ios::binary);
        if (readVolumeProfiles(input, volumes)) {
            selectedVolume_ = 0;
            volumeFileStatus_ = uiText("Profiles loaded");
        } else {
            volumeFileStatus_ = uiText("Could not load profiles");
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(uiText("Save profiles"))) {
        const auto path = std::filesystem::u8path(volumePath_);
        std::ostringstream data;
        if (path.empty() || !writeVolumeProfiles(data, volumes)) {
            volumeFileStatus_ = uiText("Provide a valid profile path and settings");
        } else {
            auto temporary = path;
            temporary += ".tmp-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
            std::ofstream output(temporary, std::ios::binary);
            output << data.str();
            output.close();
            std::error_code error;
            if (output) std::filesystem::rename(temporary, path, error);
            volumeFileStatus_ = output && !error ? uiText("Profiles saved") : uiText("Could not save profiles");
            if (!output || error) {
                std::error_code ignored;
                std::filesystem::remove(temporary, ignored);
            }
        }
    }
    if (!volumeFileStatus_.empty()) ImGui::TextUnformatted(volumeFileStatus_.c_str());
    if (ImGui::Button(uiText("Add volume"))) {
        VolumeProfile added;
        if (chineseUi()) added.name = "效果区域";
        added.name += " " + std::to_string(volumes.size() + 1);
        captureVolumeProfile(added, options);
        volumes.push_back(std::move(added));
        selectedVolume_ = volumes.size() - 1;
    }
    if (!volumes.empty()) {
        selectedVolume_ = (std::min)(selectedVolume_, volumes.size() - 1);
        if (ImGui::BeginCombo(uiText("Volume"), volumes[selectedVolume_].name.c_str())) {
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
        if (ImGui::InputText(fieldLabel(uiText("Name")).c_str(), name, sizeof(name))) volume.name = name;
        ImGui::Checkbox(uiText("Enabled"), &volume.enabled);
        ImGui::SameLine();
        ImGui::Checkbox(uiText("Global"), &volume.global);
        ImGui::DragInt(fieldLabel(uiText("Priority")).c_str(), &volume.priority);
        ImGui::SliderFloat(fieldLabel(uiText("Weight")).c_str(), &volume.weight, 0.f, 1.f);
        if (!volume.global) {
            ImGui::DragFloat3(fieldLabel(uiText("Center (m)")).c_str(), &volume.center.x, .05f);
            ImGui::DragFloat(fieldLabel(uiText("Radius (m)")).c_str(), &volume.radius, .05f, .01f, 10000.f);
            ImGui::DragFloat(fieldLabel(uiText("Falloff (m)")).c_str(), &volume.falloff, .05f, 0.f, volume.radius);
        }
        if (ImGui::Button(uiText("Capture scene and display settings"))) captureVolumeProfile(volume, options);
        const auto mode = [](const char* label, VolumeOverride& overrideMode) {
            int choice = static_cast<int>(overrideMode);
            if (settingCombo(label, choice, {"Inherit", "Blend", "Bypass"})) overrideMode = static_cast<VolumeOverride>(choice);
        };
        mode("Fog", volume.fog.mode);
        mode("Auto Exposure", volume.exposure.mode);
        mode("Tone Curve and Dither", volume.tone.mode);
        mode("Scene Grade", volume.grade.mode);
        mode("Depth of Field", volume.depthOfField.mode);
        mode("Display Lens", volume.lens.mode);
        if (ImGui::Button(uiText("Remove volume"))) volumes.erase(volumes.begin() + selectedVolume_);
    }
    if (frame.color) {
        ImGui::Separator();
        ImGui::Text(uiText("Fog  %s"), uiText(sceneFogStatusText(frame.sceneFog)));
        if (presentation.content == EditorDisplayContent::Scene) {
            ImGui::Text(uiText("Exposure  %s"), uiText(exposureStatusText(frame.exposure)));
            if (frame.appliedToneCurve)
                ImGui::Text(uiText("Tone curve  %s"), *frame.appliedToneCurve == ToneCurve::Filmic ? "Filmic" : uiText("Exponential"));
            ImGui::Text(uiText("Grade  %s"), uiText(sceneGradeStatusText(frame.sceneGrade)));
            ImGui::Text(uiText("Depth of field  %s"), uiText(depthOfFieldStatusText(frame.depthOfField)));
            ImGui::Text(uiText("Lens  %s"), frame.displayLensApplied ? uiText("active") : uiText("bypassed"));
        } else {
            switch (presentation.content) {
            case EditorDisplayContent::FroxelSlice:
                if (frame.froxelFog.debugSlice) ImGui::Text(uiText("Presented fog slice  %u"), *frame.froxelFog.debugSlice);
                else ImGui::TextUnformatted(uiText("Presented fog slice"));
                break;
            case EditorDisplayContent::TemporalDiagnostic: ImGui::TextUnformatted(uiText("Presented temporal diagnostic")); break;
            case EditorDisplayContent::None: ImGui::TextUnformatted(uiText("No image presented")); break;
            default: break;
            }
            ImGui::TextUnformatted(uiText("Scene display stages bypassed"));
        }
        ImGui::Text(uiText("Output dither  %s"), presentation.dither ? uiText("active") : uiText("bypassed"));
    }
}

void EditorUI::drawEnvironment(RenderFrameOptions& frameOptions, const RenderedFrame& frame,
    const EditorPresentation& presentation) {
    ImGui::ColorEdit3(fieldLabel(uiText("Scene Clear Color")).c_str(), &frameOptions.clearColor.x);
    ImGui::SliderFloat(fieldLabel(uiText("Exposure")).c_str(), &frameOptions.display.exposure, 0.1f, 5.0f, "%.2f");
    int toneCurve = static_cast<int>(frameOptions.display.toneCurve);
    if (settingCombo("Tone Curve", toneCurve, {"Exponential", "Filmic"})) {
        frameOptions.display.toneCurve = static_cast<ToneCurve>(toneCurve);
    }
    if (frameOptions.display.toneCurve == ToneCurve::Filmic)
        ImGui::DragFloat(fieldLabel(uiText("Filmic White Point")).c_str(), &frameOptions.display.filmicWhitePoint, .05f, .1f, 128.f, "%.2f");
    ImGui::Checkbox(uiText("Display Dither"), &frameOptions.display.dither);
    auto& grade = frameOptions.display.grade;
    ImGui::Checkbox(uiText("Scene Grade"), &grade.enabled);
    if (grade.enabled) {
        ImGui::DragFloat3(fieldLabel(uiText("White Balance RGB")).c_str(), &grade.whiteBalance.x, .01f, .25f, 4.f, "%.2f");
        ImGui::DragFloat(fieldLabel(uiText("Grade Contrast")).c_str(), &grade.contrast, .01f, .25f, 2.f, "%.2f");
        ImGui::DragFloat3(fieldLabel(uiText("Shadows (EV)")).c_str(), &grade.shadows.x, .01f, -4.f, 4.f, "%.2f");
        ImGui::DragFloat3(fieldLabel(uiText("Midtones (EV)")).c_str(), &grade.midtones.x, .01f, -4.f, 4.f, "%.2f");
        ImGui::DragFloat3(fieldLabel(uiText("Highlights (EV)")).c_str(), &grade.highlights.x, .01f, -4.f, 4.f, "%.2f");
        if (frame.color) ImGui::TextUnformatted(uiText(sceneGradeStatusText(frame.sceneGrade)));
    }
    auto& dof = frameOptions.depthOfField;
    ImGui::Checkbox(uiText("Depth of Field"), &dof.enabled);
    if (dof.enabled) {
        ImGui::DragFloat(fieldLabel(uiText("Focus (m)")).c_str(), &dof.focusMeters, .01f, .11f, 100.f, "%.2f");
        ImGui::DragFloat(fieldLabel(uiText("F-number")).c_str(), &dof.fNumber, .02f, .5f, 32.f, "%.2f");
        ImGui::DragFloat(fieldLabel(uiText("Sensor Height (mm)")).c_str(), &dof.sensorHeightMm, .1f, 4.f, 80.f, "%.1f");
        ImGui::SliderFloat(fieldLabel(uiText("CoC Radius Limit (px)")).c_str(), &dof.maxRadiusPixels, .5f, 28.f, "%.1f");
        if (frame.color) ImGui::TextUnformatted(uiText(depthOfFieldStatusText(frame.depthOfField)));
    }
    auto& lens = frameOptions.display.lens;
    ImGui::Checkbox(uiText("Display Lens"), &lens.enabled);
    if (lens.enabled) {
        ImGui::SliderFloat(fieldLabel(uiText("Vignette")).c_str(), &lens.vignette, 0.f, 1.f, "%.2f");
        ImGui::SliderFloat(fieldLabel(uiText("Vignette Radius")).c_str(), &lens.vignetteRadius, 0.f, 4.f, "%.2f");
        ImGui::SliderFloat(fieldLabel(uiText("Lens Distortion")).c_str(), &lens.distortion, -.25f, .25f, "%.3f");
        ImGui::SliderFloat(fieldLabel(uiText("Chromatic Aberration")).c_str(), &lens.chromaticAberration, 0.f, .1f, "%.3f");
        ImGui::SliderFloat(fieldLabel(uiText("Lens Zoom")).c_str(), &lens.zoom, 1.f, 2.f, "%.2f");
        ImGui::SliderFloat(fieldLabel(uiText("Film Grain")).c_str(), &lens.grain, 0.f, .25f, "%.3f");
        if (frame.displayColor) ImGui::TextUnformatted(frame.displayLensApplied ? uiText("Display lens active") : uiText("Display lens bypassed"));
    }
    auto& autoExposure = frameOptions.display.autoExposure;
    ImGui::Checkbox(uiText("Auto Exposure"), &autoExposure.enabled);
    if (autoExposure.enabled) {
        ImGui::SliderFloat2(fieldLabel(uiText("Meter Percentiles")).c_str(), &autoExposure.includedPercentiles.x, 0.f, 1.f, "%.2f");
        ImGui::SliderFloat2(fieldLabel(uiText("Exposure Limits (EV)")).c_str(), &autoExposure.exposureEv.x, -16.f, 16.f, "%.2f");
        ImGui::DragFloat(fieldLabel(uiText("Brighten (s)")).c_str(), &autoExposure.brightenSeconds, .01f, 0.f, 10.f, "%.2f");
        ImGui::DragFloat(fieldLabel(uiText("Darken (s)")).c_str(), &autoExposure.darkenSeconds, .01f, 0.f, 10.f, "%.2f");
        if (frame.color) ImGui::TextUnformatted(uiText(exposureStatusText(frame.exposure)));
    }
    if (ImGui::CollapsingHeader(uiText("Scene Fog"))) {
        auto& fog = frameOptions.analyticFog;
        auto& volume = frameOptions.froxelFog;
        // 两条路径共用全局介质。体积雾失败时可走解析近似，不会叠加两次。
        const char* modes[] = {uiText("None"), uiText("Analytic Fog"), uiText("Froxel Fog")};
        int mode = volume.enabled ? 2 : (fog.enabled ? 1 : 0);
        if (ImGui::Combo(fieldLabel(uiText("Fog Mode")).c_str(), &mode, modes, IM_ARRAYSIZE(modes))) {
            fog.enabled = mode == 1;
            volume.enabled = mode == 2;
        }
        if (mode != 0 && fog.extinction == 0.f)
            ImGui::TextWrapped(uiText("Zero extinction: only local media in froxel mode can contribute."));
        if (volume.enabled) {
            if (ImGui::InputScalar(fieldLabel(uiText("Tile Size (px)")).c_str(), ImGuiDataType_U32, &volume.tileSize))
                volume.budgetTileLimit = 0; // 手动指定后严格使用用户的分块。
            if (volume.budgetTileLimit)
                ImGui::TextWrapped(uiText("Budget tile limit: %u px. Editing the size disables automatic fitting."),
                    volume.budgetTileLimit);
            ImGui::InputScalar(fieldLabel(uiText("Depth Slices")).c_str(), ImGuiDataType_U32, &volume.depthSlices);
            int fogDebugView = static_cast<int>(volume.debugView);
            if (settingCombo("Fog Slice View", fogDebugView,
                {"Scene", "Density", "Source", "Scattering", "Transmittance"})) {
                volume.debugView = static_cast<FroxelDebugView>(fogDebugView);
            }
            if (volume.debugView != FroxelDebugView::None) {
                ImGui::InputScalar(fieldLabel(uiText("Fog Slice Index")).c_str(), ImGuiDataType_U32, &volume.debugSlice);
                if (frame.froxelFog.debugSlice)
                    ImGui::Text(uiText("Showing fog slice %u"), *frame.froxelFog.debugSlice);
                else if (frame.color)
                    ImGui::TextUnformatted(uiText("Fog slice unavailable"));
            }
            ImGui::Checkbox(uiText("Fog GPU Timings"), &volume.measureGpu);
            if (volume.measureGpu && frame.color) {
                const auto& samples = frame.froxelFog.gpu;
                if (!samples.available) ImGui::TextUnformatted(uiText("Fog GPU timestamps unavailable"));
                for (std::size_t stage = 0; stage < samples.stages.size(); ++stage) {
                    if (const auto& sample = samples.stages[stage]) {
                        ImGui::Text(uiText("%s %.3f ms (%llu frames ago)"), uiText(froxelGpuStageText(static_cast<FroxelGpuStage>(stage))),
                            sample->milliseconds, static_cast<unsigned long long>(sample->framesAgo));
                    }
                }
            }
            ImGui::Checkbox(uiText("Directional Scattering"), &volume.directionalLighting.enabled);
            if (volume.directionalLighting.enabled) {
                ImGui::ColorEdit3(fieldLabel(uiText("Global Scattering Albedo")).c_str(),
                    &volume.directionalLighting.scatteringAlbedo.x, ImGuiColorEditFlags_Float);
                ImGui::SliderFloat(fieldLabel(uiText("Anisotropy")).c_str(), &volume.directionalLighting.anisotropy, -.95f, .95f);
                if (frame.color) ImGui::TextUnformatted(uiText(froxelDirectionalLightingText(frame.froxelFog.directionalLighting)));
                if (frame.froxelFog.directionalShadowProjections)
                    ImGui::Text(uiText("Shadow Projections %u"), frame.froxelFog.directionalShadowProjections);
            }
            ImGui::Checkbox(uiText("Fog History"), &volume.temporal.enabled);
            if (volume.temporal.enabled) {
                ImGui::Checkbox(uiText("Subcell Jitter"), &volume.temporal.jitter);
                ImGui::SliderFloat(fieldLabel(uiText("Fog History Feedback")).c_str(), &volume.temporal.feedback, 0.f, .98f);
                if (frame.color) ImGui::TextUnformatted(uiText(froxelTemporalStatusText(frame.froxelFog.temporal)));
            }
            ImGui::Checkbox(uiText("Local Light Scattering"), &volume.localLighting.enabled);
            if (volume.localLighting.enabled) {
                int samples = static_cast<int>(std::clamp(volume.localLighting.depthSamples, 1u, 8u));
                if (ImGui::SliderInt(fieldLabel(uiText("Local light samples per layer")).c_str(), &samples, 1, 8,
                    "%d", ImGuiSliderFlags_AlwaysClamp))
                    volume.localLighting.depthSamples = static_cast<std::uint32_t>(samples);
                ImGui::InputScalar(fieldLabel(uiText("Lights per Sample")).c_str(), ImGuiDataType_U32, &volume.localLighting.maxLightsPerVoxel);
                ImGui::InputScalar(fieldLabel(uiText("Shadowed Lights per Sample")).c_str(), ImGuiDataType_U32, &volume.localLighting.maxShadowedLightsPerVoxel);
                ImGui::ColorEdit3(fieldLabel(uiText("Local Light Albedo")).c_str(), &volume.localLighting.scatteringAlbedo.x, ImGuiColorEditFlags_Float);
                ImGui::SliderFloat(fieldLabel(uiText("Local Light Anisotropy")).c_str(), &volume.localLighting.anisotropy, -.95f, .95f);
                if (frame.color) {
                    ImGui::TextUnformatted(uiText(froxelLocalLightingText(frame.froxelFog.localLighting)));
                    if (frame.froxelFog.localShadowProjections)
                        ImGui::Text(uiText("Local Fog Shadow Projections: %u"), frame.froxelFog.localShadowProjections);
                }
            }
        }
        if (mode != 0) {
            ImGui::ColorEdit3(fieldLabel(uiText("Fog Color (linear)")).c_str(), &fog.color.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
            ImGui::DragFloat(fieldLabel(uiText("Extinction (m^-1)")).c_str(), &fog.extinction, .005f, 0.f, 5.f, "%.3f");
            ImGui::DragFloat(fieldLabel(uiText("Reference Height (m)")).c_str(), &fog.referenceHeight, .1f);
            ImGui::DragFloat(fieldLabel(uiText("Height Falloff (m^-1)")).c_str(), &fog.heightFalloff, .005f, 0.f, 5.f, "%.3f");
            ImGui::DragFloat(fieldLabel(uiText("Max Distance (m)##fog")).c_str(), &fog.maxDistance, .1f, .01f, 1000.f, "%.2f");
            if (frame.color) {
                ImGui::TextUnformatted(uiText(sceneFogStatusText(frame.sceneFog)));
                if (frame.transparentFogDraws) ImGui::Text(uiText("Fogged Transparent Draws: %u"), frame.transparentFogDraws);
            }
            if (frame.froxelFog.fallback != FroxelFogFallback::None)
                ImGui::TextUnformatted(uiText(froxelFogFallbackText(frame.froxelFog.fallback)));
            if (frame.sceneFog == SceneFogStatus::Froxel) {
                const auto grid = frame.froxelFog.extent;
                ImGui::Text(uiText("Applied fog tile: %u px"), frame.froxelFog.tileSize);
                ImGui::Text(uiText("Grid %u x %u x %u, %.2f MiB"), grid.x, grid.y, grid.z, frame.froxelFog.imageBytes / (1024.0 * 1024.0));
                if (frame.froxelFog.localMediaCount > 0)
                    ImGui::Text(uiText("Local media %u, tile references %u"), frame.froxelFog.localMediaCount, frame.froxelFog.localTileReferences);
            }
        }
    }
    if (ImGui::CollapsingHeader(uiText("Volumes"))) drawVolumes(frameOptions, frame, presentation);
}

void EditorUI::drawWindowControls(EditorWindowControls* windowControls) {
    if (windowControls && ImGui::CollapsingHeader(uiText("Window presentation"))) {
        const auto& status = windowControls->applied;
        ImGui::Text(uiText("Window %d x %d, UI %.0f%%"), status.logicalSize.x, status.logicalSize.y, status.uiScale * 100.f);
        ImGui::Text(uiText("Framebuffer %d x %d"), status.framebufferSize.x, status.framebufferSize.y);
        ImGui::Checkbox(uiText("VSync"), &windowControls->requested.vsync);
        ImGui::CheckboxFlags(uiText("Gamepad navigation"), &ImGui::GetIO().ConfigFlags, ImGuiConfigFlags_NavEnableGamepad);
        ImGui::SliderInt(fieldLabel(uiText("Frame limit (FPS)")).c_str(), &windowControls->requested.frameLimit, 0,
            ViewerPresentationSettings::maximumFrameLimit, "%d", ImGuiSliderFlags_AlwaysClamp);
        if (windowControls->requested.frameLimit == 0) ImGui::TextDisabled(uiText("Frame limit off"));
    }
}

void EditorUI::drawRendering(RenderFrameOptions& frameOptions, const RenderedFrame& frame,
    bool presented, EditorWindowControls* windowControls, Renderer& renderer) {
    const auto sceneSamples = frame.color ? frame.sceneSamples : 0;
    const auto sampleFallback = frame.sceneSampleFallback;
    ImGui::Checkbox(uiText("Light Markers"), &frameOptions.debugLightMarkers);
    drawWindowControls(windowControls);
    auto& style = frameOptions.sceneStyle;
    int mode = static_cast<int>(style.mode);
    const char* styles[] = {"材质原貌", "动画插画"};
    if (ImGui::Combo(fieldLabel("场景风格").c_str(), &mode, styles, IM_ARRAYSIZE(styles)))
        style.mode = static_cast<SceneStyle>(mode);
    if (style.mode != SceneStyle::Material && ImGui::TreeNode("场景着色")) {
        ImGui::SliderFloat(fieldLabel("风格强度").c_str(), &style.strength, 0.f, 1.f, "%.2f");
        ImGui::SliderFloat(fieldLabel("明暗过渡").c_str(), &style.softness, 0.f, .5f, "%.2f");
        ImGui::ColorEdit3(fieldLabel("暗部色调").c_str(), &style.shadowTint.x);
        ImGui::TextWrapped("作用于内置光照材质。专用 Toon 材质沿用独立色阶，天空与水面单独着色。");
        ImGui::TreePop();
    }
    ImGui::TextUnformatted("SSAA 每轴倍率");
    auto& ssaa = frameOptions.ssaa;
    if (ImGui::RadioButton("1x", ssaa.scale == SsaaScale::Off)) ssaa.scale = SsaaScale::Off;
    ImGui::SameLine();
    if (ImGui::RadioButton("1.5x", ssaa.scale == SsaaScale::OneAndHalf)) ssaa.scale = SsaaScale::OneAndHalf;
    ImGui::SameLine();
    if (ImGui::RadioButton("2x", ssaa.scale == SsaaScale::Double)) ssaa.scale = SsaaScale::Double;
    if (ssaa.scale != SsaaScale::Off) {
        if (ImGui::RadioButton("面积 Box", ssaa.filter == SsaaFilter::Box)) ssaa.filter = SsaaFilter::Box;
        ImGui::SameLine();
        if (ImGui::RadioButton("三角 Tent", ssaa.filter == SsaaFilter::Tent)) ssaa.filter = SsaaFilter::Tent;
        ImGui::TextWrapped("暂停抖动、动态分辨率、重建和 MSAA，回到 1x 恢复原偏好。");
    }
    if (frame.requestedSsaa != SsaaScale::Off || frame.ssaaFallback != SsaaFallback::None) {
        ImGui::TextWrapped("本帧 SSAA 请求 %.1fx · 实际 %.1fx · %s", ssaaFactor(frame.requestedSsaa),
            ssaaFactor(frame.appliedSsaa), frame.appliedSsaa == SsaaScale::Off ? "--" :
            frame.ssaaFilter == SsaaFilter::Tent ? "Tent" : "Box");
        switch (frame.ssaaFallback) {
        case SsaaFallback::Backend: ImGui::TextWrapped("当前后端不支持 SSAA"); break;
        case SsaaFallback::Dimension: ImGui::TextWrapped("纹理尺寸超限或设备未报告上限"); break;
        case SsaaFallback::Budget: ImGui::TextWrapped("预计峰值 %.1f MiB 超过预算", frame.ssaaPeakBytes / 1048576.); break;
        case SsaaFallback::Allocation: ImGui::TextWrapped("附件格式或分配失败，保留可用档位"); break;
        case SsaaFallback::Shader: ImGui::TextWrapped("低通程序或屏幕几何不可用"); break;
        case SsaaFallback::Resolve: ImGui::TextWrapped("低通失败，回退到当前帧 HDR"); break;
        default: break;
        }
    }
    if (frame.viewHistoryStatus == ViewHistoryStatus::TargetChanged) ImGui::TextWrapped("网格变化，已重置视图历史");
    ImGui::BeginDisabled(ssaa.scale != SsaaScale::Off);
    ImGui::SliderFloat(fieldLabel(uiText("Render scale")).c_str(), &frameOptions.renderScale, .25f, 1.f, "%.2f");
    if (frame.color) {
        ImGui::Text(uiText("Scene %d x %d | Display %d x %d"),
            frame.sceneExtent.x, frame.sceneExtent.y, frame.displayExtent.x, frame.displayExtent.y);
    }
    auto& dynamic = frameOptions.dynamicResolution;
    ImGui::Checkbox(uiText("Dynamic resolution"), &dynamic.enabled);
    if (dynamic.enabled) {
        ImGui::SliderFloat(fieldLabel(uiText("Minimum scale")).c_str(), &dynamic.minimumScale, .25f, 1.f, "%.2f");
        ImGui::SliderFloat(fieldLabel(uiText("GPU budget (ms)")).c_str(), &dynamic.targetGpuMs, .1f, 50.f, "%.2f");
    }
    if (presented && frame.dynamicResolution.enabled) {
        const auto& status = frame.dynamicResolution;
        if (status.meanGpuMs) ImGui::Text(uiText("GPU %.2f ms | target scale %.4f"), *status.meanGpuMs, status.targetScale);
        else if (status.gpuTimingAvailable) ImGui::Text(uiText("Waiting for GPU time | target %.4f"), status.targetScale);
        else ImGui::TextDisabled(uiText("GPU timer unavailable | fixed scale %.2f"), status.targetScale);
    }
    ImGui::EndDisabled();
    int antiAliasing = 0;
    if (frameOptions.display.antiAliasing == DisplayAntiAliasing::FXAA)
        antiAliasing = frameOptions.display.fxaaQuality == FxaaQuality::Low ? 1 : 2;
    if (frameOptions.display.antiAliasing == DisplayAntiAliasing::SMAA) antiAliasing = 3;
    if (settingCombo("Display anti-aliasing", antiAliasing,
        {"None", "FXAA Low", "FXAA High", "SMAA 1x"})) {
        const DisplayAntiAliasing modes[]{DisplayAntiAliasing::None, DisplayAntiAliasing::FXAA,
            DisplayAntiAliasing::FXAA, DisplayAntiAliasing::SMAA};
        frameOptions.display.antiAliasing = modes[antiAliasing];
        frameOptions.display.fxaaQuality = antiAliasing == 1 ? FxaaQuality::Low : FxaaQuality::High;
    }
    if (frameOptions.display.antiAliasing == DisplayAntiAliasing::SMAA) {
        int view = static_cast<int>(frameOptions.display.smaaView);
        if (settingCombo("SMAA view", view, {"Final", "Edges", "Weights"}))
            frameOptions.display.smaaView = static_cast<SmaaView>(view);
    }
    // 下拉框修改下一帧的请求，本帧仍显示与本帧请求对应的结果。
    ImGui::BeginDisabled(ssaa.scale != SsaaScale::Off);
    int upscaler = static_cast<int>(frameOptions.upscaler);
    if (settingCombo("Upscaler", upscaler,
        {"Spatial", "Native TAA", "TAAU", "FSR", "DLSS", "XeSS"})) {
        frameOptions.upscaler = static_cast<UpscalerMode>(upscaler);
        if (frameOptions.requestsTemporalReconstruction()) frameOptions.sceneSamples = 1;
    }
    if (presented) {
        if (frame.requestedUpscaler == frame.appliedUpscaler) {
            ImGui::Text(uiText("Frame upscaler: %s"), uiText(upscalerModeText(frame.appliedUpscaler)));
        } else {
            ImGui::Text(uiText("Frame upscaler: %s -> %s"), uiText(upscalerModeText(frame.requestedUpscaler)), uiText(upscalerModeText(frame.appliedUpscaler)));
        }
        if (frame.requestedUpscalerAvailability != UpscalerAvailability::Available)
            ImGui::TextDisabled("%s", uiText(upscalerAvailabilityText(frame.requestedUpscalerAvailability)));
        if (frame.upscalerFallback != UpscalerFallback::None)
            ImGui::TextDisabled("%s", uiText(upscalerFallbackText(frame.upscalerFallback)));
    }
    if (frameOptions.requestsTemporalReconstruction()) {
        int mode = static_cast<int>(frameOptions.temporalDebug);
        if (settingCombo("Temporal view", mode,
            {"Final", "Jitter only", "Velocity", "Reprojection", "Rejection",
            "Clip difference", "History weight"}))
            frameOptions.temporalDebug = static_cast<TemporalDebugView>(mode);
    }
    ImGui::EndDisabled();
    // 在默认使用 SSAA 或 TAA 的预设里也能直接切换到多重采样。
    const auto frameSampleRequest = frameOptions.sceneSamples;
    const bool otherSampling = ssaa.scale != SsaaScale::Off || frameOptions.requestsTemporalReconstruction();
    if (otherSampling) ImGui::TextWrapped(uiText("Selecting MSAA switches to spatial reconstruction without SSAA."));
    int requestedSamples = otherSampling ? 0 : (frameSampleRequest == 4 ? 2 : (frameSampleRequest == 2 ? 1 : 0));
    if (ImGui::Combo(fieldLabel(uiText("Scene MSAA")).c_str(), &requestedSamples, "1x\0" "2x\0" "4x\0")) {
        frameOptions.sceneSamples = 1u << requestedSamples;
        if (requestedSamples > 0) {
            ssaa.scale = SsaaScale::Off;
            frameOptions.upscaler = UpscalerMode::Spatial;
            frameOptions.temporalDebug = TemporalDebugView::Off;
        }
    }
    if (sceneSamples) {
        ImGui::Text(uiText("Frame MSAA: requested %ux, active %ux"), frame.requestedSceneSamples, sceneSamples);
        if (sampleFallback != SceneSampleFallback::None)
            ImGui::TextWrapped(uiText("MSAA fallback: %s"), uiText(sceneSampleFallbackText(sampleFallback)));
        if (frame.sceneDepthResolved)
            ImGui::TextWrapped(uiText("Opaque MSAA, resolved depth for effects and transparency."));
        else if (sceneSamples > 1)
            ImGui::TextWrapped(uiText("MSAA uses sorted transparency without refraction or Toon outlines."));
    }
    drawLighting(frameOptions, frame, renderer);
    if (ImGui::CollapsingHeader(uiText("Post-processing"))) drawPostProcessing(frameOptions, frame);
}

void EditorUI::drawLighting(RenderFrameOptions& frameOptions, const RenderedFrame& frame, Renderer& renderer) {
    const auto sceneSamples = frame.color ? frame.sceneSamples : 0;
    if (ImGui::CollapsingHeader(uiText("Local Lighting"))) {
        const char* modes[]{uiText("Automatic"), uiText("Fixed"), uiText("Clustered")};
        auto requested = static_cast<int>(frameOptions.localLighting.mode);
        if (ImGui::Combo(fieldLabel(uiText("Local Lights")).c_str(), &requested, modes, IM_ARRAYSIZE(modes))) {
            frameOptions.localLighting.mode = static_cast<LocalLightingMode>(requested);
            clusterLightSample_.reset();
        }
        if (ImGui::InputScalar(fieldLabel(uiText("Cluster Index Capacity")).c_str(), ImGuiDataType_U32, &frameOptions.localLighting.indexCapacity))
            clusterLightSample_.reset();
        if (frame.color) {
            const auto& lights = frame.localLights;
            ImGui::Text(uiText("Applied: %s"), modes[static_cast<int>(lights.applied)]);
            ImGui::Text(uiText("Clustered / fixed draws: %zu / %zu"), lights.clusteredDraws, lights.fixedDraws);
            ImGui::Text(uiText("Clipped points / spots: %zu / %zu"), lights.clippedPointLights, lights.clippedSpotLights);
            const char* fallback[]{"", uiText("No local lights"), uiText("Device capability unavailable"), uiText("Cluster shader unavailable"),
                uiText("Cluster grid unavailable"), uiText("Cluster buffer binding unavailable")};
            if (lights.fallback != LocalLightingFallback::None)
                ImGui::TextUnformatted(fallback[static_cast<int>(lights.fallback)]);
            if (lights.clusterDimensions.x) {
                ImGui::Text(uiText("Grid: %u x %u x %u | Capacity: %u"), lights.clusterDimensions.x, lights.clusterDimensions.y,
                    lights.clusterDimensions.z, lights.indexCapacity);
                if (ImGui::Button(uiText("Read Cluster Counts"))) clusterLightSample_ = renderer.readLastClusterLightMetrics();
                if (clusterLightSample_) {
                    const auto& metrics = *clusterLightSample_;
                    ImGui::Text(uiText("Sampled requested / written / overflow: %u / %u / %u"), metrics.requestedIndices,
                        metrics.writtenIndices, metrics.overflowIndices);
                    ImGui::Text(uiText("Sampled peak lights per cluster: %u"), metrics.maxLightsInCluster);
                }
            } else clusterLightSample_.reset();
        }
    }

    if (ImGui::CollapsingHeader(uiText("Screen Space AO"))) {
        auto& ao = frameOptions.screenSpaceAo;
        ImGui::Checkbox(uiText("Enable AO"), &ao.enabled);
        if (ao.enabled) {
            int algorithm = static_cast<int>(ao.algorithm);
            if (ImGui::Combo(fieldLabel(uiText("Algorithm")).c_str(), &algorithm, "SSAO\0GTAO\0")) ao.algorithm = static_cast<ScreenSpaceAoAlgorithm>(algorithm);
            ImGui::SliderFloat(fieldLabel(uiText("Radius (world units)")).c_str(), &ao.radius, .01f, 12.f, "%.2f", ImGuiSliderFlags_Logarithmic);
            ImGui::SliderFloat(fieldLabel(uiText("Occlusion Strength")).c_str(), &ao.strength, 0.f, 4.f);
            if (frame.color) {
                if (frame.ambientOcclusionHalf && frame.appliedScreenSpaceAo)
                    ImGui::Text(uiText("%s active at %u x %u"), screenSpaceAoAlgorithmText(*frame.appliedScreenSpaceAo),
                        frame.ambientOcclusionHalf->width(), frame.ambientOcclusionHalf->height());
                else if (frame.sceneSamples > 1) ImGui::TextUnformatted(uiText("AO requires single-sample scene depth"));
                else ImGui::TextUnformatted(uiText("AO unavailable for this frame"));
            }
        }
    }

    if (ImGui::CollapsingHeader(uiText("Screen Space Reflections"))) {
        auto& reflections = frameOptions.screenSpaceReflection;
        ImGui::Checkbox(uiText("Enable SSR"), &reflections.enabled);
        ImGui::Checkbox(uiText("Export SSR Trace"), &reflections.exportTrace);
        if (ImGui::Button(uiText("Measure SSR Hits"))) reflections.measureTrace = true;
        if (reflectionSample_) {
            const auto& counts = reflectionSample_->counts;
            if (!counts) ImGui::TextUnformatted(uiText("SSR measurement unavailable"));
            else if (const auto eligible = counts->eligiblePixels(); eligible > 0) {
                ImGui::Text(uiText("Sample hit rate: %.1f%% (%u / %u)"),
                    100.0 * counts->hitPixels / eligible, counts->hitPixels, eligible);
                ImGui::Text(reflectionSample_->composited ? uiText("Sample probe fallback: %u") : uiText("Sample trace misses: %u"), counts->missedPixels);
            } else ImGui::TextUnformatted(uiText("Sample has no eligible opaque pixels"));
        }
        if (reflections.enabled || reflections.exportTrace) {
            ImGui::SliderFloat(fieldLabel(uiText("Max Distance (world units)")).c_str(), &reflections.maxDistance, .1f, 80.f, "%.2f", ImGuiSliderFlags_Logarithmic);
            ImGui::SliderFloat(fieldLabel(uiText("Hit Thickness (world units)")).c_str(), &reflections.thickness, .001f, 2.f, "%.3f", ImGuiSliderFlags_Logarithmic);
            ImGui::SliderFloat(fieldLabel(uiText("Roughness Limit")).c_str(), &reflections.roughnessLimit, .05f, 1.f);
            if (frame.color && reflections.enabled) ImGui::TextUnformatted(frame.screenSpaceReflectionApplied ?
                uiText("SSR composition active") : uiText("Using probe lighting"));
            if (frame.color && reflections.exportTrace) {
                if (const auto* trace = frame.screenSpaceReflectionTrace)
                    ImGui::Text(uiText("Trace: %u x %u"), trace->width(), trace->height());
                else ImGui::TextUnformatted(uiText("Trace unavailable for this frame"));
            }
        }
    }
}

void EditorUI::drawPostProcessing(RenderFrameOptions& frameOptions, const RenderedFrame& frame) {
    const auto sceneSamples = frame.color ? frame.sceneSamples : 0;
    auto& selectedLens = frameOptions.effect;
    const char* lensLabel = "";
    const auto selectEffect = [&](const char* label, PostProcessEffect effect) {
        const bool selected = selectedLens == effect;
        if (ImGui::RadioButton(label, selected)) selectedLens = effect;
        if (selectedLens == effect) lensLabel = label;
    };
    selectEffect(uiText("Origin"), PostProcessEffect::None);
    sameLineIfFits(uiText("Radial"), true);
    selectEffect(uiText("Radial"), PostProcessEffect::RadialBlur);
    sameLineIfFits(uiText("Afterimage"), true);
    selectEffect(uiText("Afterimage"), PostProcessEffect::Afterimage);
    sameLineIfFits(uiText("Ripple"), true);
    selectEffect(uiText("Ripple"), PostProcessEffect::Ripple);
    selectEffect(uiText("Shutter Blur"), PostProcessEffect::ShutterBlur);
    const bool afterimageBlocked = frameOptions.requestsTemporalReconstruction() && selectedLens == PostProcessEffect::Afterimage;
    bool shutterBlocked = false;
    if (afterimageBlocked) ImGui::TextDisabled(uiText("Afterimage is bypassed during temporal reconstruction."));
    if (selectedLens == PostProcessEffect::ShutterBlur) {
        auto& shutter = frameOptions.shutterBlur;
        ImGui::SliderFloat(fieldLabel(uiText("Shutter (s)")).c_str(), &shutter.shutterSeconds, 0.f, 1.f / 15.f, "%.4f");
        ImGui::SliderFloat(fieldLabel(uiText("Max radius (px)")).c_str(), &shutter.maxRadiusPx, 0.f, 128.f, "%.1f");
        // 请求摘要使用控件刚写入的设置；上方 Frame MSAA 显示上一次渲染结果。
        const bool requestedGrid = !frameOptions.requestsTemporalReconstruction() &&
            !frameOptions.useHaltonJitter && frameOptions.jitterPixels == glm::vec2(0.f);
        shutterBlocked = !requestedGrid || !shutter.enabled();
        if (!requestedGrid) ImGui::TextDisabled(uiText("Shutter blur requires spatial reconstruction without jitter."));
        else if (!shutter.enabled()) ImGui::TextDisabled(uiText("Set positive exposure and radius for Shutter Blur."));
    }
    auto& bloom = frameOptions.bloom;
    ImGui::Checkbox("Bloom", &bloom.enabled);
    if (bloom.enabled) {
        ImGui::SliderFloat(fieldLabel(uiText("Bloom intensity")).c_str(), &bloom.intensity, 0.0f, 4.0f, "%.2f");
        int source = bloom.source == BloomSource::SceneHighlights ? 1 : 0;
        if (settingCombo("Bloom source", source, {"Emissive mask", "Scene highlights"})) {
            bloom.source = source ? BloomSource::SceneHighlights : BloomSource::EmissiveMask;
        }
        if (bloom.source == BloomSource::SceneHighlights) {
            ImGui::DragFloat(fieldLabel(uiText("Luminance threshold")).c_str(), &bloom.highlights.threshold, .05f, 0.0f, FLT_MAX);
            ImGui::DragFloat(fieldLabel(uiText("Knee half-width (capped at threshold)")).c_str(), &bloom.highlights.knee, .05f, 0.0f, FLT_MAX);
        }
    }
    if (selectedLens == PostProcessEffect::RadialBlur) {
        ImGui::SliderFloat2(fieldLabel(uiText("Radial center UV")).c_str(), &frameOptions.radialBlur.centerUV.x, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat(fieldLabel(uiText("Radial strength")).c_str(), &frameOptions.radialBlur.strength, 0.0f, 1.0f, "%.2f");
        auto& filter = frameOptions.radialBlur.pixelFilter;
        ImGui::Checkbox(uiText("Pixel filter"), &filter.enabled);
        if (filter.enabled) {
            ImGui::DragFloat(fieldLabel(uiText("Inner radius (px)")).c_str(), &filter.innerRadiusPx, 1.0f, 0.0f, FLT_MAX, "%.1f");
            ImGui::DragFloat(fieldLabel(uiText("Outer radius (px)")).c_str(), &filter.outerRadiusPx, 1.0f, 0.0f, FLT_MAX, "%.1f");
            ImGui::DragFloat(fieldLabel(uiText("Max length (px)")).c_str(), &filter.maxLengthPx, 1.0f, 0.0f, FLT_MAX, "%.1f");
            ImGui::SliderFloat(fieldLabel(uiText("Source weight")).c_str(), &filter.sourceWeight, 0.0f, 1.0f, "%.2f");
            constexpr RadialSampleCount counts[]{RadialSampleCount::Four, RadialSampleCount::Ten, RadialSampleCount::Sixteen};
            int index = filter.samples == counts[0] ? 0 : filter.samples == counts[2] ? 2 : 1;
            if (ImGui::Combo(fieldLabel(uiText("Radial taps")).c_str(), &index, "4\0" "10\0" "16\0")) filter.samples = counts[index];
        }
    }
    if (selectedLens == PostProcessEffect::Ripple) {
        auto& ripple = frameOptions.pixelRipple;
        ImGui::Checkbox(uiText("Pixel ripple"), &ripple.enabled);
        if (ripple.enabled) {
            ImGui::SliderFloat2(fieldLabel(uiText("Wave center UV")).c_str(), &ripple.centerUV.x, 0.0f, 1.0f);
            ImGui::DragFloat(fieldLabel(uiText("Amplitude (px)")).c_str(), &ripple.amplitudePx, .1f, 0.0f, FLT_MAX);
            ImGui::DragFloat(fieldLabel(uiText("Wavelength (px)")).c_str(), &ripple.wavelengthPx, .5f, 1.0f, FLT_MAX);
            ImGui::DragFloat(fieldLabel(uiText("Wave speed (px/s)")).c_str(), &ripple.speedPxPerSecond, 1.0f, 0.0f, FLT_MAX);
            ImGui::DragFloat(fieldLabel(uiText("Wave radius (px)")).c_str(), &ripple.radiusPx, 1.0f, 0.0f, FLT_MAX);
            if (ImGui::Button(uiText("Restart wave"))) ripple.startTimeSeconds = frameOptions.time;
        }
    }
    const auto stages = resolvePostProcess(frameOptions);
    const bool hasLens = stages.lensEffect != PostProcessEffect::None && !afterimageBlocked && !shutterBlocked;
    ImGui::Text(uiText("Requested HDR: Scene%s%s%s"), stages.bloomIntensity > 0.0f ? " -> Bloom" : "",
        hasLens ? " -> " : "", hasLens ? lensLabel : "");
}

}
