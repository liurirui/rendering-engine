#include "ViewerSession.h"

#include <Engine/Renderer/RenderFrameOptions.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace realtimerenderingengine {

ViewerSession::ViewerSession(AssetManager& assets, ViewerSceneKind kind, ViewerLegacyScene legacyScene,
    const ViewerShadowOptions& shadowOptions, const ViewerImportOptions& importOptions)
    : kind_(kind), scene_(legacyScene == ViewerLegacyScene::OpenGL ? "scene" : "Vulkan viewer"),
      camera_(glm::vec3(0.f, 0.f, 3.f)),
      document_(initializeScene(assets, legacyScene, shadowOptions), assets, "viewer-" + std::to_string(static_cast<int>(kind))),
      modelImport_(assets, scene_, importOptions), textures_(assets, modelImport_.queue()) {
    if (kind_ == ViewerSceneKind::Default && legacyScene == ViewerLegacyScene::VulkanSmoke) {
        // 七帧烟测的模型在首帧前同步挂接，文档仍按导入模型登记。
        const auto model = assets.loadModelAsset("tests/fixtures/packed.gltf");
        if (!model || !document_.attachModel(*model)) throw std::runtime_error("Vulkan Viewer smoke model failed to load.");
    }
}

ViewerSession::~ViewerSession() {
    close();
}

Scene& ViewerSession::initializeScene(AssetManager& assets, ViewerLegacyScene legacyScene,
    const ViewerShadowOptions& shadowOptions) {
    switch (kind_) {
    case ViewerSceneKind::Temporal:
        if (!temporalDemo_.initialize(scene_, assets)) throw std::runtime_error("Temporal demo geometry unavailable.");
        break;
    case ViewerSceneKind::Shadow: {
        const auto demo = addViewerShadowDemo(scene_, assets, viewerShadowDemoOrigin, shadowOptions);
        if (!demo.caster) throw std::runtime_error("Directional shadow demo geometry unavailable.");
        directionalShadowCaster_ = demo.caster;
        camera_.setPosition(demo.cameraPosition);
        break;
    }
    case ViewerSceneKind::SpotShadow: {
        const auto demo = addViewerSpotShadowDemo(scene_, assets);
        if (!demo.caster) throw std::runtime_error("Spot shadow demo geometry unavailable.");
        camera_.setPosition(demo.cameraPosition);
        break;
    }
    case ViewerSceneKind::PointShadow: {
        const auto demo = addViewerPointShadowDemo(scene_, assets);
        if (!demo.caster) throw std::runtime_error("Point shadow demo geometry unavailable.");
        camera_.setPosition(demo.cameraPosition);
        break;
    }
    case ViewerSceneKind::PbrGrid:
    case ViewerSceneKind::LocalFog: {
        const auto grid = addViewerPbrGrid(scene_, assets);
        if (!grid) throw std::runtime_error("PBR sphere grid unavailable.");
        if (kind_ == ViewerSceneKind::LocalFog && !addViewerLocalFog(scene_))
            throw std::runtime_error("Local fog demo media unavailable.");
        camera_.setPosition(grid.cameraPosition);
        break;
    }
    case ViewerSceneKind::Glass:
        if (!addViewerGlassDemo(scene_, assets)) throw std::runtime_error("Glass demo geometry unavailable.");
        camera_.setPosition(viewerGlassCameraPosition);
        break;
    case ViewerSceneKind::WeightedTransparency:
        if (!addViewerWeightedTransparencyDemo(scene_, assets))
            throw std::runtime_error("Weighted transparency demo geometry unavailable.");
        camera_.setPosition({0.f, 0.f, 4.f});
        break;
    case ViewerSceneKind::Default:
        initializeLegacyScene(assets, legacyScene);
        break;
    }
    return scene_;
}

void ViewerSession::initializeLegacyScene(AssetManager& assets, ViewerLegacyScene legacyScene) {
    const auto* floor = createViewerFloor(scene_, assets);
    if (legacyScene != ViewerLegacyScene::OpenGL && (!floor || !floor->resolvedMaterial().hasDiffuseMap()))
        throw std::runtime_error("Vulkan scene texture failed to load.");
    if (floor) floorTarget_ = MaterialTarget::capture(scene_, *floor, MaterialScope::Instance);
    if (!addViewerBloomSample(scene_, assets)) {
        if (legacyScene == ViewerLegacyScene::VulkanSmoke)
            throw std::runtime_error("Vulkan Viewer Bloom sample failed to load.");
        Logger::Warn("Viewer Bloom sample could not be created.");
    }
    scene_.setEnvironmentHdrPath("resources/textures/hdr/newport_loft.hdr");
    scene_.AddLight(LightType::Direction, glm::vec3(-.5f, -.8f, -.5f), glm::vec3(1.f), 2.f);
    if (legacyScene == ViewerLegacyScene::OpenGL) {
        pointLights_ = {
            addViewerPointLight(scene_, assets, "Red Point Light",
                {0.f, 6.f, 5.f}, {1.f, 0.f, 0.f}, 1.f, 7.f, {6.f, 0.f, 0.f}),
            addViewerPointLight(scene_, assets, "Green Point Light",
                {2.f, 1.f, -3.f}, {0.f, 1.f, 0.f}, 1.f, 4.f, {0.f, 4.5f, 0.f}),
            addViewerPointLight(scene_, assets, "Blue Point Light",
                {3.f, 8.5f, 0.f}, {0.f, 0.f, 1.f}, 1.2f, 7.f, {0.f, 0.f, 9.2f}),
            addViewerPointLight(scene_, assets, "White Point Light",
                {-8.f, 3.f, -1.f}, {1.f, 1.f, 1.f}, .9f, 5.f, {2.9f, 2.9f, 2.9f}),
        };
    } else {
        camera_.setPosition({0.f, 1.75f, 2.f});
        camera_.setOrientation(-90.f, -26.f);
        pointLights_[0] = addViewerPointLight(scene_, assets, "Violet Point Light",
            {.6f, 1.f, -.75f}, {.8f, .6f, 1.f}, 1.f, 8.f, {2.5f, 1.55f, 4.1f});
    }
    accentLights_ = addViewerAccentLights(scene_, assets);
    if (legacyScene == ViewerLegacyScene::VulkanSmoke) {
        if (!pointLights_[0].hasEmitter() || std::any_of(accentLights_.begin(), accentLights_.end(),
            [](const ViewerLightEmitter& light) { return !light.hasEmitter(); }))
            throw std::runtime_error("Vulkan Viewer light emitter failed to load.");
    }
}

std::string ViewerSession::sceneLabel() const {
    switch (kind_) {
    case ViewerSceneKind::Temporal: return temporalDemo_.playbackLabel();
    case ViewerSceneKind::Shadow: return "Directional shadows";
    case ViewerSceneKind::SpotShadow: return "Spot shadows";
    case ViewerSceneKind::PointShadow: return "Point shadows";
    case ViewerSceneKind::PbrGrid: return "PBR material spheres";
    case ViewerSceneKind::LocalFog: return "Local fog";
    case ViewerSceneKind::Glass: return "Glass transmission";
    case ViewerSceneKind::WeightedTransparency: return "Weighted transparency";
    case ViewerSceneKind::Default: return {};
    }
    return {};
}

glm::vec4 ViewerSession::clearColor() const {
    if (kind_ == ViewerSceneKind::PbrGrid || kind_ == ViewerSceneKind::LocalFog)
        return {.023f, .026f, .031f, 1.f};
    return {.45f, .55f, .60f, 1.f};
}

void ViewerSession::pollImports(RenderFrameOptions& options) {
    modelImport_.advance(scene_, &document_, &camera_);
    if (textures_.poll(scene_, document_.history())) options.resetMotionHistory = true;
}

void ViewerSession::advanceFrame(double monotonicSeconds, const ViewerFrameInput& input, RenderFrameOptions& options) {
    double elapsed = 0.;
    if (std::isfinite(monotonicSeconds)) {
        if (previousFrameTime_ && monotonicSeconds >= *previousFrameTime_) elapsed = monotonicSeconds - *previousFrameTime_;
        previousFrameTime_ = monotonicSeconds;
    } else {
        suspendFrame();
    }
    sceneSeconds_ += elapsed;
    options.time = static_cast<float>(sceneSeconds_);
    flyCamera_.move(input.cameraMotion, static_cast<float>(elapsed));
    for (const auto& light : pointLights_) light.syncLightPosition(scene_);
    for (const auto& light : accentLights_) light.syncLightPosition(scene_);
    if (isTemporalDemo() && temporalInput_.update(input.temporalKeys, temporalDemo_, scene_, camera_, input.acceptTemporalKeys))
        options.resetMotionHistory = true;
    if (elapsed > 0.) scene_.advanceModelPlaybacks(elapsed);
}

void ViewerSession::close() {
    if (closed_) return;
    closed_ = true;
    textures_.cancel();
    modelImport_.close();
    modelImport_.queue().pollTexture();
}

}
