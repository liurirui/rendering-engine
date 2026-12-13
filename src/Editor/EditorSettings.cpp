#include "InspectorLayout.h"
#include "EditorUI.h"

#include <Engine/Assets/AssetManager.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Renderer/Volume/VolumeProfile.h>
#include <imgui.h>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace realtimerenderingengine {

void EditorUI::drawVolumes(RenderFrameOptions& options, const RenderedFrame& frame, const EditorPresentation& presentation) {
    auto& volumes = options.volumeProfiles;
    ImGui::InputText(fieldLabel("Profile file").c_str(), volumePath_, sizeof(volumePath_));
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
        if (ImGui::InputText(fieldLabel("Name").c_str(), name, sizeof(name))) volume.name = name;
        ImGui::Checkbox("Enabled", &volume.enabled);
        ImGui::SameLine();
        ImGui::Checkbox("Global", &volume.global);
        ImGui::DragInt(fieldLabel("Priority").c_str(), &volume.priority);
        ImGui::SliderFloat(fieldLabel("Weight").c_str(), &volume.weight, 0.f, 1.f);
        if (!volume.global) {
            ImGui::DragFloat3(fieldLabel("Center (m)").c_str(), &volume.center.x, .05f);
            ImGui::DragFloat(fieldLabel("Radius (m)").c_str(), &volume.radius, .05f, .01f, 10000.f);
            ImGui::DragFloat(fieldLabel("Falloff (m)").c_str(), &volume.falloff, .05f, 0.f, volume.radius);
        }
        if (ImGui::Button("Capture scene and display settings")) captureVolumeProfile(volume, options);
        const auto mode = [](const char* label, VolumeOverride& overrideMode) {
            int choice = static_cast<int>(overrideMode);
            if (ImGui::Combo(fieldLabel(label).c_str(), &choice, "Inherit\0Blend\0Bypass\0")) overrideMode = static_cast<VolumeOverride>(choice);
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
}

void EditorUI::drawEnvironment(RenderFrameOptions& frameOptions, const RenderedFrame& frame,
    const EditorPresentation& presentation) {
    ImGui::ColorEdit3(fieldLabel("Scene Clear Color").c_str(), &frameOptions.clearColor.x);
    ImGui::SliderFloat(fieldLabel("Exposure").c_str(), &frameOptions.display.exposure, 0.1f, 5.0f, "%.2f");
    int toneCurve = static_cast<int>(frameOptions.display.toneCurve);
    if (ImGui::Combo(fieldLabel("Tone Curve").c_str(), &toneCurve, "Exponential\0Filmic\0")) {
        frameOptions.display.toneCurve = static_cast<ToneCurve>(toneCurve);
    }
    if (frameOptions.display.toneCurve == ToneCurve::Filmic)
        ImGui::DragFloat(fieldLabel("Filmic White Point").c_str(), &frameOptions.display.filmicWhitePoint, .05f, .1f, 128.f, "%.2f");
    ImGui::Checkbox("Display Dither", &frameOptions.display.dither);
    auto& grade = frameOptions.display.grade;
    ImGui::Checkbox("Scene Grade", &grade.enabled);
    if (grade.enabled) {
        ImGui::DragFloat3(fieldLabel("White Balance RGB").c_str(), &grade.whiteBalance.x, .01f, .25f, 4.f, "%.2f");
        ImGui::DragFloat(fieldLabel("Grade Contrast").c_str(), &grade.contrast, .01f, .25f, 2.f, "%.2f");
        ImGui::DragFloat3(fieldLabel("Shadows (EV)").c_str(), &grade.shadows.x, .01f, -4.f, 4.f, "%.2f");
        ImGui::DragFloat3(fieldLabel("Midtones (EV)").c_str(), &grade.midtones.x, .01f, -4.f, 4.f, "%.2f");
        ImGui::DragFloat3(fieldLabel("Highlights (EV)").c_str(), &grade.highlights.x, .01f, -4.f, 4.f, "%.2f");
        if (frame.color) ImGui::TextUnformatted(sceneGradeStatusText(frame.sceneGrade));
    }
    auto& dof = frameOptions.depthOfField;
    ImGui::Checkbox("Depth of Field", &dof.enabled);
    if (dof.enabled) {
        ImGui::DragFloat(fieldLabel("Focus (m)").c_str(), &dof.focusMeters, .01f, .11f, 100.f, "%.2f");
        ImGui::DragFloat(fieldLabel("F-number").c_str(), &dof.fNumber, .02f, .5f, 32.f, "%.2f");
        ImGui::DragFloat(fieldLabel("Sensor Height (mm)").c_str(), &dof.sensorHeightMm, .1f, 4.f, 80.f, "%.1f");
        ImGui::SliderFloat(fieldLabel("CoC Radius Limit (px)").c_str(), &dof.maxRadiusPixels, .5f, 28.f, "%.1f");
        if (frame.color) ImGui::TextUnformatted(depthOfFieldStatusText(frame.depthOfField));
    }
    auto& lens = frameOptions.display.lens;
    ImGui::Checkbox("Display Lens", &lens.enabled);
    if (lens.enabled) {
        ImGui::SliderFloat(fieldLabel("Vignette").c_str(), &lens.vignette, 0.f, 1.f, "%.2f");
        ImGui::SliderFloat(fieldLabel("Vignette Radius").c_str(), &lens.vignetteRadius, 0.f, 4.f, "%.2f");
        ImGui::SliderFloat(fieldLabel("Lens Distortion").c_str(), &lens.distortion, -.25f, .25f, "%.3f");
        ImGui::SliderFloat(fieldLabel("Chromatic Aberration").c_str(), &lens.chromaticAberration, 0.f, .1f, "%.3f");
        ImGui::SliderFloat(fieldLabel("Lens Zoom").c_str(), &lens.zoom, 1.f, 2.f, "%.2f");
        ImGui::SliderFloat(fieldLabel("Film Grain").c_str(), &lens.grain, 0.f, .25f, "%.3f");
        if (frame.displayColor) ImGui::TextUnformatted(frame.displayLensApplied ? "Display lens active" : "Display lens bypassed");
    }
    auto& autoExposure = frameOptions.display.autoExposure;
    ImGui::Checkbox("Auto Exposure", &autoExposure.enabled);
    if (autoExposure.enabled) {
        ImGui::SliderFloat2(fieldLabel("Meter Percentiles").c_str(), &autoExposure.includedPercentiles.x, 0.f, 1.f, "%.2f");
        ImGui::SliderFloat2(fieldLabel("Exposure Limits (EV)").c_str(), &autoExposure.exposureEv.x, -16.f, 16.f, "%.2f");
        ImGui::DragFloat(fieldLabel("Brighten (s)").c_str(), &autoExposure.brightenSeconds, .01f, 0.f, 10.f, "%.2f");
        ImGui::DragFloat(fieldLabel("Darken (s)").c_str(), &autoExposure.darkenSeconds, .01f, 0.f, 10.f, "%.2f");
        if (frame.color) ImGui::TextUnformatted(exposureStatusText(frame.exposure));
    }
    if (ImGui::CollapsingHeader("Scene Fog")) {
        auto& fog = frameOptions.analyticFog;
        auto& volume = frameOptions.froxelFog;
        ImGui::Checkbox("Enable Analytic Fog", &fog.enabled);
        ImGui::Checkbox("Enable Froxel Fog", &volume.enabled);
        if (volume.enabled) {
            ImGui::InputScalar(fieldLabel("Tile Size (px)").c_str(), ImGuiDataType_U32, &volume.tileSize);
            ImGui::InputScalar(fieldLabel("Depth Slices").c_str(), ImGuiDataType_U32, &volume.depthSlices);
            int fogDebugView = static_cast<int>(volume.debugView);
            if (ImGui::Combo(fieldLabel("Fog Slice View").c_str(), &fogDebugView, "Scene\0Density\0Source\0Scattering\0Transmittance\0")) {
                volume.debugView = static_cast<FroxelDebugView>(fogDebugView);
            }
            if (volume.debugView != FroxelDebugView::None) {
                ImGui::InputScalar(fieldLabel("Fog Slice Index").c_str(), ImGuiDataType_U32, &volume.debugSlice);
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
                ImGui::ColorEdit3(fieldLabel("Global Scattering Albedo").c_str(), &volume.directionalLighting.scatteringAlbedo.x, ImGuiColorEditFlags_Float);
                ImGui::SliderFloat(fieldLabel("Anisotropy").c_str(), &volume.directionalLighting.anisotropy, -.95f, .95f);
                if (frame.color) ImGui::TextUnformatted(froxelDirectionalLightingText(frame.froxelFog.directionalLighting));
                if (frame.froxelFog.directionalShadowProjections)
                    ImGui::Text("Shadow Projections %u", frame.froxelFog.directionalShadowProjections);
            }
            ImGui::Checkbox("Fog History", &volume.temporal.enabled);
            if (volume.temporal.enabled) {
                ImGui::Checkbox("Subcell Jitter", &volume.temporal.jitter);
                ImGui::SliderFloat(fieldLabel("Fog History Feedback").c_str(), &volume.temporal.feedback, 0.f, .98f);
                if (frame.color) ImGui::TextUnformatted(froxelTemporalStatusText(frame.froxelFog.temporal));
            }
            ImGui::Checkbox("Local Light Scattering", &volume.localLighting.enabled);
            if (volume.localLighting.enabled) {
                ImGui::InputScalar(fieldLabel("Lights per Voxel").c_str(), ImGuiDataType_U32, &volume.localLighting.maxLightsPerVoxel);
                ImGui::InputScalar(fieldLabel("Shadowed Lights per Voxel").c_str(), ImGuiDataType_U32, &volume.localLighting.maxShadowedLightsPerVoxel);
                ImGui::ColorEdit3(fieldLabel("Local Light Albedo").c_str(), &volume.localLighting.scatteringAlbedo.x, ImGuiColorEditFlags_Float);
                ImGui::SliderFloat(fieldLabel("Local Light Anisotropy").c_str(), &volume.localLighting.anisotropy, -.95f, .95f);
                if (frame.color) {
                    ImGui::TextUnformatted(froxelLocalLightingText(frame.froxelFog.localLighting));
                    if (frame.froxelFog.localShadowProjections)
                        ImGui::Text("Local Fog Shadow Projections: %u", frame.froxelFog.localShadowProjections);
                }
            }
        }
        if (fog.enabled || volume.enabled) {
            ImGui::ColorEdit3(fieldLabel("Fog Color (linear)").c_str(), &fog.color.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
            ImGui::DragFloat(fieldLabel("Extinction (m^-1)").c_str(), &fog.extinction, .005f, 0.f, 5.f, "%.3f");
            ImGui::DragFloat(fieldLabel("Reference Height (m)").c_str(), &fog.referenceHeight, .1f);
            ImGui::DragFloat(fieldLabel("Height Falloff (m^-1)").c_str(), &fog.heightFalloff, .005f, 0.f, 5.f, "%.3f");
            ImGui::DragFloat(fieldLabel("Max Distance (m)##fog").c_str(), &fog.maxDistance, .1f, .01f, 1000.f, "%.2f");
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
    if (ImGui::CollapsingHeader("Volumes")) drawVolumes(frameOptions, frame, presentation);
}

void EditorUI::drawWindowControls(EditorWindowControls* windowControls) {
    if (windowControls && ImGui::CollapsingHeader("Window presentation")) {
        const auto& status = windowControls->applied;
        ImGui::Text("Window %d x %d, UI %.0f%%", status.logicalSize.x, status.logicalSize.y, status.uiScale * 100.f);
        ImGui::Text("Framebuffer %d x %d", status.framebufferSize.x, status.framebufferSize.y);
        ImGui::Checkbox("VSync", &windowControls->requested.vsync);
        ImGui::SliderInt(fieldLabel("Frame limit (FPS)").c_str(), &windowControls->requested.frameLimit, 0,
            ViewerPresentationSettings::maximumFrameLimit, "%d", ImGuiSliderFlags_AlwaysClamp);
        if (windowControls->requested.frameLimit == 0) ImGui::TextDisabled("Frame limit off");
    }
}

void EditorUI::drawRendering(RenderFrameOptions& frameOptions, const RenderedFrame& frame,
    bool presented, EditorWindowControls* windowControls, Renderer& renderer) {
    const auto sceneSamples = frame.color ? frame.sceneSamples : 0;
    const auto sampleFallback = frame.sceneSampleFallback;
    ImGui::Checkbox("Light Markers", &frameOptions.debugLightMarkers);
    drawWindowControls(windowControls);
    ImGui::SliderFloat(fieldLabel("Render scale").c_str(), &frameOptions.renderScale, .25f, 1.f, "%.2f");
    if (frame.color) {
        ImGui::Text("Scene %d x %d | Display %d x %d",
            frame.sceneExtent.x, frame.sceneExtent.y, frame.displayExtent.x, frame.displayExtent.y);
    }
    auto& dynamic = frameOptions.dynamicResolution;
    ImGui::Checkbox("Dynamic resolution", &dynamic.enabled);
    if (dynamic.enabled) {
        ImGui::SliderFloat(fieldLabel("Minimum scale").c_str(), &dynamic.minimumScale, .25f, 1.f, "%.2f");
        ImGui::SliderFloat(fieldLabel("GPU budget (ms)").c_str(), &dynamic.targetGpuMs, .1f, 50.f, "%.2f");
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
    if (ImGui::Combo(fieldLabel("Display anti-aliasing").c_str(), &antiAliasing, "None\0FXAA Low\0FXAA High\0SMAA 1x\0")) {
        const DisplayAntiAliasing modes[]{DisplayAntiAliasing::None, DisplayAntiAliasing::FXAA,
            DisplayAntiAliasing::FXAA, DisplayAntiAliasing::SMAA};
        frameOptions.display.antiAliasing = modes[antiAliasing];
        frameOptions.display.fxaaQuality = antiAliasing == 1 ? FxaaQuality::Low : FxaaQuality::High;
    }
    if (frameOptions.display.antiAliasing == DisplayAntiAliasing::SMAA) {
        int view = static_cast<int>(frameOptions.display.smaaView);
        if (ImGui::Combo(fieldLabel("SMAA view").c_str(), &view, "Final\0Edges\0Weights\0"))
            frameOptions.display.smaaView = static_cast<SmaaView>(view);
    }
    // 下拉框修改下一帧的请求，本帧仍显示与本帧请求对应的结果。
    int upscaler = static_cast<int>(frameOptions.requestedUpscaler());
    if (ImGui::Combo(fieldLabel("Upscaler").c_str(), &upscaler, "Spatial\0Native TAA\0TAAU\0FSR\0DLSS\0XeSS\0")) {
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
        if (ImGui::Combo(fieldLabel("Temporal view").c_str(), &mode, "Final\0Jitter only\0Velocity\0Reprojection\0Rejection\0Clip difference\0History weight\0"))
            frameOptions.temporalDebug = static_cast<TemporalDebugView>(mode);
    }
    const auto frameSampleRequest = frameOptions.sceneSamples;
    int requestedSamples = frameSampleRequest == 4 ? 2 : (frameSampleRequest == 2 ? 1 : 0);
    if (ImGui::Combo(fieldLabel("Scene MSAA").c_str(), &requestedSamples, "1x\0" "2x\0" "4x\0")) {
        frameOptions.sceneSamples = 1u << requestedSamples;
    }
    if (sceneSamples) {
        ImGui::Text("Frame MSAA: requested %ux, active %ux", frameSampleRequest, sceneSamples);
        if (sampleFallback != SceneSampleFallback::None)
            ImGui::Text("MSAA fallback: %s", sceneSampleFallbackText(sampleFallback));
    }
    drawLighting(frameOptions, frame, renderer);
    if (ImGui::CollapsingHeader("Post-processing")) drawPostProcessing(frameOptions, frame);
}

void EditorUI::drawLighting(RenderFrameOptions& frameOptions, const RenderedFrame& frame, Renderer& renderer) {
    const auto sceneSamples = frame.color ? frame.sceneSamples : 0;
    if (ImGui::CollapsingHeader("Local Lighting")) {
        constexpr const char* modes[]{"Automatic", "Fixed", "Clustered"};
        auto requested = static_cast<int>(frameOptions.localLighting.mode);
        if (ImGui::Combo(fieldLabel("Local Lights").c_str(), &requested, modes, IM_ARRAYSIZE(modes))) {
            frameOptions.localLighting.mode = static_cast<LocalLightingMode>(requested);
            clusterLightSample_.reset();
        }
        if (ImGui::InputScalar(fieldLabel("Cluster Index Capacity").c_str(), ImGuiDataType_U32, &frameOptions.localLighting.indexCapacity))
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
            if (ImGui::Combo(fieldLabel("Algorithm").c_str(), &algorithm, "SSAO\0GTAO\0")) ao.algorithm = static_cast<ScreenSpaceAoAlgorithm>(algorithm);
            ImGui::SliderFloat(fieldLabel("Radius (world units)").c_str(), &ao.radius, .01f, 12.f, "%.2f", ImGuiSliderFlags_Logarithmic);
            ImGui::SliderFloat(fieldLabel("Occlusion Strength").c_str(), &ao.strength, 0.f, 4.f);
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
            ImGui::SliderFloat(fieldLabel("Max Distance (world units)").c_str(), &reflections.maxDistance, .1f, 80.f, "%.2f", ImGuiSliderFlags_Logarithmic);
            ImGui::SliderFloat(fieldLabel("Hit Thickness (world units)").c_str(), &reflections.thickness, .001f, 2.f, "%.3f", ImGuiSliderFlags_Logarithmic);
            ImGui::SliderFloat(fieldLabel("Roughness Limit").c_str(), &reflections.roughnessLimit, .05f, 1.f);
            if (frame.color && reflections.enabled) ImGui::TextUnformatted(frame.screenSpaceReflectionApplied ?
                "SSR composition active" : "Using probe lighting");
            if (frame.color && reflections.exportTrace) {
                if (const auto* trace = frame.screenSpaceReflectionTrace)
                    ImGui::Text("Trace: %u x %u", trace->width(), trace->height());
                else ImGui::TextUnformatted("Trace unavailable for this frame");
            }
        }
    }
}

void EditorUI::drawPostProcessing(RenderFrameOptions& frameOptions, const RenderedFrame& frame) {
    const auto sceneSamples = frame.color ? frame.sceneSamples : 0;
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
    selectEffect("Origin", PostProcessEffect::None);
    sameLineIfFits("Radial", true);
    selectEffect("Radial", PostProcessEffect::RadialBlur);
    sameLineIfFits("Afterimage", true);
    selectEffect("Afterimage", PostProcessEffect::Afterimage);
    sameLineIfFits("Cartoon", true);
    selectEffect("Cartoon", PostProcessEffect::Cartoon);
    sameLineIfFits("Ripple", true);
    selectEffect("Ripple", PostProcessEffect::Ripple);
    selectEffect("Shutter Blur", PostProcessEffect::ShutterBlur);
    const bool afterimageBlocked = frameOptions.requestsTemporalReconstruction() && selectedLens == PostProcessEffect::Afterimage;
    bool shutterBlocked = false;
    if (afterimageBlocked) ImGui::TextDisabled("Afterimage is bypassed during temporal reconstruction.");
    if (selectedLens == PostProcessEffect::ShutterBlur) {
        auto& shutter = frameOptions.shutterBlur;
        ImGui::SliderFloat(fieldLabel("Shutter (s)").c_str(), &shutter.shutterSeconds, 0.f, 1.f / 15.f, "%.4f");
        ImGui::SliderFloat(fieldLabel("Max radius (px)").c_str(), &shutter.maxRadiusPx, 0.f, 128.f, "%.1f");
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
        ImGui::SliderFloat(fieldLabel("Bloom intensity").c_str(), &bloom.intensity, 0.0f, 4.0f, "%.2f");
        int source = bloom.source == BloomSource::SceneHighlights ? 1 : 0;
        if (ImGui::Combo(fieldLabel("Bloom source").c_str(), &source, "Emissive mask\0Scene highlights\0")) {
            bloom.source = source ? BloomSource::SceneHighlights : BloomSource::EmissiveMask;
        }
        if (bloom.source == BloomSource::SceneHighlights) {
            ImGui::DragFloat(fieldLabel("Luminance threshold").c_str(), &bloom.highlights.threshold, .05f, 0.0f, FLT_MAX);
            ImGui::DragFloat(fieldLabel("Knee half-width (capped at threshold)").c_str(), &bloom.highlights.knee, .05f, 0.0f, FLT_MAX);
        }
    }
    if (selectedLens == PostProcessEffect::RadialBlur) {
        ImGui::SliderFloat2(fieldLabel("Radial center UV").c_str(), &frameOptions.radialBlur.centerUV.x, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat(fieldLabel("Radial strength").c_str(), &frameOptions.radialBlur.strength, 0.0f, 1.0f, "%.2f");
        auto& filter = frameOptions.radialBlur.pixelFilter;
        ImGui::Checkbox("Pixel filter", &filter.enabled);
        if (filter.enabled) {
            ImGui::DragFloat(fieldLabel("Inner radius (px)").c_str(), &filter.innerRadiusPx, 1.0f, 0.0f, FLT_MAX, "%.1f");
            ImGui::DragFloat(fieldLabel("Outer radius (px)").c_str(), &filter.outerRadiusPx, 1.0f, 0.0f, FLT_MAX, "%.1f");
            ImGui::DragFloat(fieldLabel("Max length (px)").c_str(), &filter.maxLengthPx, 1.0f, 0.0f, FLT_MAX, "%.1f");
            ImGui::SliderFloat(fieldLabel("Source weight").c_str(), &filter.sourceWeight, 0.0f, 1.0f, "%.2f");
            constexpr RadialSampleCount counts[]{RadialSampleCount::Four, RadialSampleCount::Ten, RadialSampleCount::Sixteen};
            int index = filter.samples == counts[0] ? 0 : filter.samples == counts[2] ? 2 : 1;
            if (ImGui::Combo(fieldLabel("Radial taps").c_str(), &index, "4\0" "10\0" "16\0")) filter.samples = counts[index];
        }
    }
    if (selectedLens == PostProcessEffect::Ripple) {
        auto& ripple = frameOptions.pixelRipple;
        ImGui::Checkbox("Pixel ripple", &ripple.enabled);
        if (ripple.enabled) {
            ImGui::SliderFloat2(fieldLabel("Wave center UV").c_str(), &ripple.centerUV.x, 0.0f, 1.0f);
            ImGui::DragFloat(fieldLabel("Amplitude (px)").c_str(), &ripple.amplitudePx, .1f, 0.0f, FLT_MAX);
            ImGui::DragFloat(fieldLabel("Wavelength (px)").c_str(), &ripple.wavelengthPx, .5f, 1.0f, FLT_MAX);
            ImGui::DragFloat(fieldLabel("Wave speed (px/s)").c_str(), &ripple.speedPxPerSecond, 1.0f, 0.0f, FLT_MAX);
            ImGui::DragFloat(fieldLabel("Wave radius (px)").c_str(), &ripple.radiusPx, 1.0f, 0.0f, FLT_MAX);
            if (ImGui::Button("Restart wave")) ripple.startTimeSeconds = frameOptions.time;
        }
    }
    const auto stages = resolvePostProcess(frameOptions);
    const bool hasLens = stages.lensEffect != PostProcessEffect::None && !afterimageBlocked && !shutterBlocked;
    ImGui::Text("Requested HDR: Scene%s%s%s", stages.bloomIntensity > 0.0f ? " -> Bloom" : "",
        hasLens ? " -> " : "", hasLens ? lensLabel : "");
}

}
