#include "Renderer.h"
#include "MeshLod.h"
#include "SceneExtraction.h"
#include <Assets/AssetTypes.h>
#include <Scene/Scene.h>
#include <chrono>
#include <cmath>

NAMESPACE_START

const Texture2D* Renderer::render(Scene& scene, Camera& camera, const RenderFrameOptions& options) {
    return renderFrame(scene, camera, options).color;
}

RenderedFrame Renderer::renderFrame(Scene& scene, const Camera& camera, const RenderFrameOptions& options,
    GraphProfiler* profiler) {
    const auto start = std::chrono::steady_clock::now();
    auto input = extractRenderFrameInput(scene, {options.time, options.vegetationWind});
    std::optional<DirectionLight> sun;
    if (input.directionalLight && options.sceneSunScale != 1.f && std::isfinite(options.sceneSunScale)) {
        sun.emplace(*input.directionalLight);
        sun->setIntensity(sun->getIntensity() * (std::max)(0.f, options.sceneSunScale));
        input.directionalLight = &*sun;
    }
    const auto previous = viewHistories_.find(options.viewId.slot);
    const auto view = camera.getView(requestedDisplayExtent_.y > 0 ?
        float(requestedDisplayExtent_.x) / requestedDisplayExtent_.y : 1.f);
    const auto* history = previous == viewHistories_.end() ? nullptr : &previous->second;
    const bool continuous = history && !options.resetMotionHistory &&
        history->match(options.viewId, input.historyKey, true, view.cameraId) == ViewHistoryStatus::Continuous &&
        history->meshEditRevision == input.meshEditRevision;
    const bool needsMotion = options.needsSceneVelocity() || options.usesShutterBlur();
    std::uint32_t candidates = 0, simplified = 0;
    for (auto& instance : input.instances) {
        const ScenePose* last = nullptr;
        if (continuous && instance.key && (instance.lodPrimitive || needsMotion)) {
            const auto* found = history->findScenePose(*instance.key);
            if (found && found->motionGeneration == instance.motionGeneration &&
                found->geometry.lock() == instance.meshResource &&
                found->geometryRevision == instance.geometryRevision) last = found;
        }
        if (instance.lodPrimitive) {
            ++candidates;
            const auto& part = *instance.lodPrimitive;
            std::optional<std::size_t> old;
            if (last && last->selectedLevel < part.levels.size() &&
                last->range == part.levels[last->selectedLevel].range) old = last->selectedLevel;
            const auto* pose = instance.deformation ? &*instance.deformation->pose : nullptr;
            instance.selectedLevel = projectedMeshLevel(part, instance.worldMatrix, view,
                requestedDisplayExtent_.y, options.lodErrorPixels, old, pose);
            const auto& level = part.levels[instance.selectedLevel];
            instance.range = level.range;
            instance.localBounds = level.bounds;
            if (instance.selectedLevel) ++simplified;
        }
        // 级别变化时没有可靠的跨网格顶点对应，禁止借用另一段的速度。
        if (needsMotion && last && last->range == instance.range) {
            instance.previousWorldMatrix = last->world;
            instance.previousDeformation = last->deformation;
        }
    }

    const auto duration = std::chrono::steady_clock::now() - start;
    auto frame = renderFrame(input, camera, options, true, profiler);
    frame.lodCandidates = candidates;
    frame.simplifiedItems = simplified;
    frame.extractionMs = std::chrono::duration<double, std::milli>(duration).count();
    return frame;
}

NAMESPACE_END
