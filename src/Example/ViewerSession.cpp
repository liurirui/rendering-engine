#include "ViewerSession.h"

#include <Engine/Renderer/RenderFrameOptions.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace realtimerenderingengine {
namespace {

std::optional<ProjectDocument::PresetModel> loadSceneModel(AssetManager& assets, const ViewerSceneEntry& entry) {
    if (!entry.modelPath) return {};
    auto model = assets.loadModelAsset(entry.modelPath);
    if (!model || model->animations.empty()) throw std::runtime_error("Viewer preset model or animation is unavailable.");
    return ProjectDocument::PresetModel{std::move(model), entry.presetModelId};
}

}

ViewerSession::ViewerSession(AssetManager& assets, ViewerSceneKind kind, ViewerLegacyScene legacyScene,
    const ViewerShadowOptions& shadowOptions, const ViewerImportOptions& importOptions, bool restoreProject)
    : kind_(kind), scene_(legacyScene == ViewerLegacyScene::OpenGL ? "scene" : "Vulkan viewer"),
      camera_(glm::vec3(0.f, 0.f, 3.f)),
      document_(initializeScene(assets, legacyScene, shadowOptions), assets, viewerScene(kind).projectPreset,
          restoreProject ? std::nullopt : loadSceneModel(assets, viewerScene(kind))),
      modelImport_(assets, scene_, importOptions), textures_(assets, modelImport_.queue()) {
    if (kind_ == ViewerSceneKind::Character && !restoreProject) prepareCharacter(importOptions.play, true);
    if (!restoreProject) {
        if (kind_ == ViewerSceneKind::WindtideLegacy) {
            Camera street({-1.8f, 5.52f, 39.f});
            street.setOrientation(-87.9f, 13.f);
            street.setVerticalFov(59.f);
            document_.cameras().bind(camera_, &street);
        } else if (kind_ == ViewerSceneKind::Orrery) {
            Camera detail({1.28f, 2.15f, 3.47f});
            detail.setOrientation(-110.2f, -6.35f);
            detail.setVerticalFov(31.f);
            document_.cameras().bind(camera_, &detail);
        } else document_.cameras().bind(camera_);
    }
    if (kind_ == ViewerSceneKind::Default && legacyScene == ViewerLegacyScene::VulkanSmoke) {
        // 七帧烟测的模型在首帧前同步挂接，文档仍按导入模型登记。
        const auto model = assets.loadModelAsset("tests/fixtures/packed.gltf");
        if (!model || !document_.attachModel(*model)) throw std::runtime_error("Vulkan Viewer smoke model failed to load.");
    }
}

bool ViewerSession::loadProject(const std::filesystem::path& path) {
    if (!document_.open(path)) return false;
    if (kind_ == ViewerSceneKind::Character) prepareCharacter(false, false);
    document_.cameras().bind(camera_);
    return true;
}

void ViewerSession::prepareCharacter(bool play, bool applyShowcaseMaterial) {
    initialSelection_ = character_ = document_.modelInstanceNode(sceneEntry().presetModelId);
    auto* root = scene_.findNode(character_);
    // v4 的对象表是完整清单，允许用户删除最初的角色。旧版仍必须含预设模型。
    if (!root && document_.restoredNodeState()) return;
    if (!root) throw std::runtime_error("Viewer project is missing its preset character.");
    if (!document_.restoredNodeState()) {
        ModelPlaybackState state;
        state.sample.first = ModelClipSample{0, .5};
        state.playing = play;
        if (!scene_.setModelPlayback(character_, state)) throw std::runtime_error("Could not pose the Viewer preset model.");
    } else if (!scene_.modelPlayback(character_)) {
        throw std::runtime_error("Viewer preset character lost its animation binding.");
    }
    if (!document_.cameras().views().empty()) return;
    const auto bounds = frameViewerModel(scene_, *root, camera_);
    if (!bounds.isValid()) {
        // 可见性是项目状态。全隐藏时没有构图依据，保持相机和地板，不替用户重新显示角色。
        const auto visible = scene_.getVisibleMeshNodes();
        const bool hasVisibleSlot = std::any_of(visible.begin(), visible.end(), [&](const auto* node) {
            if (scene_.modelPlaybackRootId(node->getId()) != character_) return false;
            const auto& slots = node->getMeshes();
            return std::any_of(slots.begin(), slots.end(), [](const auto& mesh) { return mesh->visible; });
        });
        if (applyShowcaseMaterial || hasVisibleSlot)
            throw std::runtime_error("Viewer preset model has no visible bounds.");
        return;
    }
    const auto centre = bounds.center();
    const float radius = glm::length(bounds.extents());
    // 新项目已恢复用户编辑的地板，只有首次创建或读旧版时才按角色范围自动布置。
    if (!document_.restoredNodeState()) {
        auto& floor = scene_.getRootChildren().front()->getTransform();
        floor.setLocalPosition({centre.x, bounds.min.y - .08f * radius, centre.z});
        floor.setLocalScale(glm::vec3(.16f * radius));
    }
    if (!applyShowcaseMaterial) return;
    // 该 Collada 示例的透明材质在普通展示中不可见。只为展台实例设置不透明材质。
    for (const auto* node : scene_.getMeshNodes()) {
        if (scene_.modelPlaybackRootId(node->getId()) != character_) continue;
        for (const auto& mesh : node->getMeshes()) {
            if (!mesh->setMaterialOverride("alphaMode", MaterialAlphaMode::Opaque) ||
                !mesh->setMaterialOverride("opacity", 1.f))
                throw std::runtime_error("Could not prepare the Viewer preset model material.");
        }
    }
}

ViewerSession::~ViewerSession() {
    close();
}

Scene& ViewerSession::initializeScene(AssetManager& assets, ViewerLegacyScene legacyScene,
    const ViewerShadowOptions& shadowOptions) {
    switch (kind_) {
    case ViewerSceneKind::Windtide:
        addHarborEnvironment(scene_, assets);
        break;
    case ViewerSceneKind::WindtideLegacy:
        addViewerIsland(scene_, assets);
        camera_.setPosition({46.f, 61.f, 142.f});
        camera_.setOrientation(-108.f, -18.7f);
        camera_.setVerticalFov(45.f);
        break;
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
        if (kind_ == ViewerSceneKind::PbrGrid) initialSelection_ = grid.spheres.front().front()->getId();
        break;
    }
    case ViewerSceneKind::Orrery: {
        auto* core = addViewerOrrery(scene_, assets);
        if (!core) throw std::runtime_error("Celestial gallery unavailable.");
        showcaseSubject_ = core->getId();
        camera_.setPosition({.40f, 2.63f, 6.42f});
        camera_.setOrientation(-93.56f, -9.52f);
        camera_.setVerticalFov(37.f);
        break;
    }
    case ViewerSceneKind::LightShaft:
        if (!addViewerLightShaft(scene_, assets)) throw std::runtime_error("Light shaft scene unavailable.");
        camera_.setPosition({0.f, 2.35f, 7.5f});
        break;
    case ViewerSceneKind::Glass:
        if (!addViewerGlassDemo(scene_, assets)) throw std::runtime_error("Glass demo geometry unavailable.");
        camera_.setPosition(viewerGlassCameraPosition);
        break;
    case ViewerSceneKind::WeightedTransparency:
        if (!addViewerWeightedTransparencyDemo(scene_, assets))
            throw std::runtime_error("Weighted transparency demo geometry unavailable.");
        camera_.setPosition({0.f, 0.f, 4.f});
        break;
    case ViewerSceneKind::Character:
        if (!createViewerFloor(scene_, assets)) throw std::runtime_error("Character showcase floor unavailable.");
        scene_.setEnvironmentHdrPath("resources/textures/hdr/newport_loft.hdr");
        scene_.AddLight(LightType::Direction, {-.5f, -.8f, -.5f}, glm::vec3(1.f), 2.f);
        break;
    case ViewerSceneKind::Default:
        initializeLegacyScene(assets, legacyScene);
        break;
    }
    // 阴影等旧示例先按原 API 配灯。在文档登记和首帧提取之前移交给可编辑层级。
    const auto count = scene_.GetAllLights().size();
    if (scene_.promoteLightsToNodes().size() != count)
        throw std::runtime_error("Viewer light nodes could not be attached.");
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
    std::array<ViewerLightEmitter, 4> pointLights{};
    if (legacyScene == ViewerLegacyScene::OpenGL) {
        pointLights = {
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
        pointLights[0] = addViewerPointLight(scene_, assets, "Violet Point Light",
            {.6f, 1.f, -.75f}, {.8f, .6f, 1.f}, 1.f, 8.f, {2.5f, 1.55f, 4.1f});
    }
    const auto accentLights = addViewerAccentLights(scene_, assets);
    if (legacyScene == ViewerLegacyScene::VulkanSmoke) {
        if (!pointLights[0].hasEmitter() || std::any_of(accentLights.begin(), accentLights.end(),
            [](const ViewerLightEmitter& light) { return !light.hasEmitter(); }))
            throw std::runtime_error("Vulkan Viewer light emitter failed to load.");
    }
}

std::string ViewerSession::sceneLabel() const {
    if (isTemporalDemo()) return temporalDemo_.playbackLabel();
    if (kind_ == ViewerSceneKind::Default) return {};
    return sceneEntry().label;
}

glm::vec4 ViewerSession::clearColor() const {
    if (kind_ == ViewerSceneKind::PbrGrid || kind_ == ViewerSceneKind::LocalFog)
        return {.023f, .026f, .031f, 1.f};
    if (kind_ == ViewerSceneKind::LightShaft || kind_ == ViewerSceneKind::Orrery) return {.007f, .011f, .021f, 1.f};
    return {.45f, .55f, .60f, 1.f};
}

void ViewerSession::pollImports(RenderFrameOptions& options) {
    // 预览释放或取消前不发布异步编辑，避免加载完成在手势中间改写历史分支或相机。
    if (document_.previewing()) return;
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
    if (isTemporalDemo() && temporalInput_.update(input.temporalKeys, temporalDemo_, scene_, camera_, input.acceptTemporalKeys))
        options.resetMotionHistory = true;
    if (elapsed > 0.) scene_.advanceModelPlaybacks(elapsed, document_.playbackPreview().root());
}

void ViewerSession::sampleTick(unsigned tick, RenderFrameOptions& options) {
    const double seconds = double(tick) / 60.;
    options.time = static_cast<float>(seconds);
    if (isTemporalDemo()) temporalDemo_.setTick(scene_, tick);
    if (character_ && scene_.findNode(character_)) {
        if (!scene_.samplePlaybackAt(character_, seconds))
            throw std::runtime_error("Could not sample the Viewer character tick.");
    }
}

void ViewerSession::close() {
    if (closed_) return;
    closed_ = true;
    textures_.cancel();
    modelImport_.close();
    modelImport_.queue().pollTexture();
}

}
