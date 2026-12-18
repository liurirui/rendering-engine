#pragma once

#include "froxel_directional_fixture.h"

namespace volume_test {

template<class BeginFrame, class SubmitFrame, class ReadPixels>
void verifyFroxelLocalShadows(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, SubmitFrame submitFrame, ReadPixels readPixels, const std::function<void(bool)>& rejectAtlas = {},
    const std::function<void()>& rejectIntegration = {}) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const glm::ivec2 extent{41, 25};
    const auto center = (extent.y / 2) * extent.x + extent.x / 2;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(extent.x, extent.y);
    Scene scene("Spot and point shadows through fog");
    addFogReferencePanel(scene, assets);
    auto* board = addFogOccluder(scene, assets);
    board->getTransform().setLocalScale({.32f, .75f, 1.f});
    Camera camera({0.f, 2.f, 3.f});
    const glm::vec3 lightPosition{-.66f, 2.f, 1.7f};
    auto& pointNode = scene.addPointLight(lightPosition, {1.f, 0.f, 0.f}, 12.f);
    auto& point = *pointNode.getLight();
    point.castShadows = true;
    point.range = 3.5f;
    auto& spotNode = scene.addSpotLight(lightPosition, glm::vec3(0.f, 2.f, 0.f) - lightPosition, {0.f, 0.f, 1.f}, 12.f);
    auto& spot = *spotNode.getLight();
    spot.innerAngle = 14.f;
    spot.outerAngle = 35.f;
    spot.range = 3.5f;

    RenderFrameOptions options;
    options.clearColor = {0.f, 0.f, 0.f, 1.f};
    options.exportOpaqueColor = true;
    options.analyticFog.color = glm::vec3(0.f);
    options.analyticFog.extinction = .35f;
    options.analyticFog.maxDistance = 5.f;
    options.froxelFog.enabled = true;
    options.froxelFog.tileSize = 1;
    options.froxelFog.localLighting.enabled = true;
    options.localLighting.mode = LocalLightingMode::Fixed;
    options.localShadows.tileResolution = 128;
    options.localShadows.tileBudget = 7;
    const float transmittance = std::exp(-options.analyticFog.extinction * camera.position().z);
    struct Probe {
        glm::vec3 surface;
        glm::vec3 scattering;
        LocalShadowStats atlas;
    };
    const auto render = [&](bool localShadows, FroxelDirectionalLightingStatus directional = FroxelDirectionalLightingStatus::Disabled,
        std::uint32_t failedPasses = 0) {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        submitFrame();
        const auto wanted = localShadows ? FroxelLocalLightingStatus::ClusteredShadowed : FroxelLocalLightingStatus::Clustered;
        require(frame.color && frame.opaqueColor && frame.sceneFog == SceneFogStatus::Froxel &&
            frame.froxelFog.localLighting == wanted && frame.froxelFog.localShadowProjections == (localShadows ? 7u : 0u) &&
            frame.froxelFog.directionalLighting == directional &&
            renderer.getLastRenderGraphStats().failedPassCount == failedPasses, "local fog shadow path status differs");
        const auto surface = glm::vec3(readPixels(*frame.opaqueColor)[center]);
        const auto fogged = glm::vec3(readPixels(*frame.color)[center]);
        return Probe{surface, fogged - transmittance * surface, frame.localShadows};
    };

    const FogEvidence evidence(backend);
    if (evidence) {
        const glm::ivec2 captureExtent{164, 100};
        const auto referenceOptions = options;
        renderer.resize(captureExtent.x, captureExtent.y);
        options.froxelFog.tileSize = 2;
        options.froxelFog.temporal.enabled = true;
        options.froxelFog.temporal.jitter = true;
        const float pointIntensity = point.intensity;
        point.intensity = 0.f;
        board->getTransform().setLocalPosition({-.34f, 2.f, .84f});
        for (unsigned frameIndex = 0; frameIndex < 24; ++frameIndex) {
            const float phase = float(frameIndex) / 23.f;
            options.time = phase * 2.f;
            const glm::vec3 position = lightPosition + glm::vec3(1.25f * phase, 0.f, 0.f);
            spotNode.getTransform().setLocalPosition(position);
            spot.direction = glm::vec3(-.55f + 1.1f * phase, 2.f, 0.f) - position;
            beginFrame();
            const auto frame = renderer.renderFrame(scene, camera, options);
            submitFrame();
            require(frame.color && frame.sceneFog == SceneFogStatus::Froxel && frame.froxelFog.localShadowProjections == 1,
                "moving spotlight evidence lost its froxel shadow projection");
            evidence.write("moving-spotlight", frameIndex, captureExtent, readPixels(*frame.color));
        }
        point.intensity = pointIntensity;
        spotNode.getTransform().setLocalPosition(lightPosition);
        spot.direction = glm::vec3(0.f, 2.f, 0.f) - lightPosition;
        renderer.resize(extent.x, extent.y);
        options = referenceOptions;
    }
    board->getTransform().setLocalPosition({-4.f, 2.f, .84f});
    const auto open = render(true);
    // 挡板放在同一光束上且留出相机中心射线，固定接收面深度和雾透射率。
    board->getTransform().setLocalPosition({-.34f, 2.f, .84f});
    const auto blocked = render(true);
    const auto cached = render(true);
    require(open.surface.r - blocked.surface.r > .05f && open.surface.b - blocked.surface.b > .05f &&
        open.scattering.r - blocked.scattering.r > .009f && open.scattering.b - blocked.scattering.b > .009f &&
        cached.surface == blocked.surface && cached.scattering == blocked.scattering && cached.atlas.reusedTiles == 7,
        "local shadow atlas did not independently darken both surface and medium for point and spot");
    std::cout << backend << " local fog shadows: point surface R " << open.surface.r << " -> " << blocked.surface.r
        << ", scatter R " << open.scattering.r << " -> " << blocked.scattering.r
        << ", spot surface B " << open.surface.b << " -> " << blocked.surface.b
        << ", scatter B " << open.scattering.b << " -> " << blocked.scattering.b << '\n';

    options.froxelFog.localLighting.maxShadowedLightsPerVoxel = 1;
    const auto one = render(true);
    options.froxelFog.localLighting.maxShadowedLightsPerVoxel = 0;
    const auto bypass = render(false);
    require(one.surface == blocked.surface && bypass.surface == blocked.surface &&
        std::abs(one.scattering.r - blocked.scattering.r) < .001f && std::abs(one.scattering.b - bypass.scattering.b) < .001f &&
        bypass.scattering.r - one.scattering.r > .009f && bypass.scattering.b - blocked.scattering.b > .009f,
        "per-froxel shadow budget changed the surface or selected the wrong contributing light");

    options.froxelFog.localLighting.maxShadowedLightsPerVoxel = 4;
    options.localShadows.tileBudget = 0;
    const auto noTiles = render(false);
    require(glm::length(noTiles.scattering - bypass.scattering) < .001f,
        "atlas allocation budget changed unshadowed local scattering");
    options.localShadows.tileBudget = 7;
    if (rejectAtlas) {
        const auto warmed = render(true);
        require(warmed.atlas.renderedTiles == 7, "atlas fault test did not initialize its cache");
        // 移灯只令六个点光面失效。图集已初始化，但本帧需要更新的面失败后不能采样旧深度。
        pointNode.getTransform().setLocalPosition(lightPosition + glm::vec3(.025f, 0.f, 0.f));
        rejectAtlas(true);
        const auto rejected = render(false, FroxelDirectionalLightingStatus::Disabled, 1);
        rejectAtlas(false);
        options.localShadows.tileBudget = 0;
        const auto shiftedUnshadowed = render(false);
        const float error = glm::length(rejected.scattering - shiftedUnshadowed.scattering);
        require(error < .001f && rejected.surface == shiftedUnshadowed.surface &&
            rejected.atlas.renderedTiles == 0 && rejected.atlas.reusedTiles == 0,
            "failed local atlas refresh reused stale shadows");
        pointNode.getTransform().setLocalPosition(lightPosition);
        options.localShadows.tileBudget = 7;
        const auto recovered = render(true);
        require(recovered.surface == blocked.surface && recovered.scattering == blocked.scattering,
            "local fog shadow atlas did not recover on the next frame");
        std::cout << backend << " local atlas refresh failure retained unshadowed surface and fog, error=" << error << '\n';
    }

    auto& sunNode = scene.addDirectionalLight({0.f, 0.f, -1.f}, {0.f, 1.f, 0.f}, 2.f);
    auto& sun = *sunNode.getLight();
    sun.directionalShadow.width = sun.directionalShadow.height = 128;
    sun.directionalShadow.cascadeCount = 3;
    sun.directionalShadow.maxDistance = 7.f;
    options.froxelFog.directionalLighting.enabled = true;
    const auto both = render(true, FroxelDirectionalLightingStatus::Shadowed);
    require(std::abs(both.scattering.r - blocked.scattering.r) < .001f && std::abs(both.scattering.b - blocked.scattering.b) < .001f &&
        both.scattering.g > blocked.scattering.g + .01f, "volume did not sample directional and local shadow maps together");
    std::cout << backend << " local fog shadow budget one/zero, cache reuse, and dual atlas verified\n";
    if (rejectIntegration) {
        rejectIntegration();
        beginFrame();
        const auto fallback = renderer.renderFrame(scene, camera, options);
        submitFrame();
        require(fallback.color && fallback.opaqueColor && fallback.sceneFog == SceneFogStatus::Analytic &&
            fallback.froxelFog.localLighting == FroxelLocalLightingStatus::Unavailable &&
            fallback.froxelFog.directionalLighting == FroxelDirectionalLightingStatus::Unavailable &&
            fallback.froxelFog.localShadowProjections == 0 && fallback.froxelFog.directionalShadowProjections == 0 &&
            fallback.localShadows.reusedTiles == 7 && renderer.getLastRenderGraphStats().failedPassCount == 1,
            "analytic fallback published volume shadow projections from a failed integration");
        const auto surface = glm::vec3(readPixels(*fallback.opaqueColor)[center]);
        const auto fogged = glm::vec3(readPixels(*fallback.color)[center]);
        const float error = glm::length(fogged - transmittance * surface);
        require(error < .00002f, "failed integration did not keep the analytic fog reference");
        std::cout << backend << " fog integration failure published zero volume shadow projections, analytic RGB error="
            << error << '\n';
    }
    // 只保留聚光，验证提取、表面、阴影图集和体积看见同一盏灯。
    const auto allLights = extractRenderFrameInput(scene);
    require(allLights.pointLights.size() == 1 && allLights.spotLights.size() == 1 &&
        allLights.directionalLight && allLights.lightLifetime->size() == 3, "missing or duplicated node light");
    pointNode.setVisible(false);
    sunNode.setVisible(false);
    auto* lamp = &spotNode;
    board->getTransform().setLocalPosition({-4.f, 2.f, .84f});
    options.froxelFog.directionalLighting.enabled = false;
    const auto sample = [&](bool active) {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        submitFrame();
        require(frame.color && frame.opaqueColor && frame.sceneFog == SceneFogStatus::Froxel &&
            frame.froxelFog.localShadowProjections == (active ? 1u : 0u) &&
            frame.localShadows.requestedTiles == (active ? 1u : 0u) && !renderer.getLastRenderGraphStats().failedPassCount,
            "node spotlight did not publish the expected surface and volume shadow projection");
        const auto surface = glm::vec3(readPixels(*frame.opaqueColor)[center]);
        const auto fogged = glm::vec3(readPixels(*frame.color)[center]);
        return Probe{surface, fogged - transmittance * surface, frame.localShadows};
    };
    const auto on = sample(true);
    const auto repeat = sample(true);
    lamp->getTransform().setLocalRotation({0.f, 180.f, 0.f});
    const auto turned = sample(true);
    lamp->getTransform().setLocalRotation({});
    lamp->getTransform().setLocalPosition(lightPosition + glm::vec3(.12f, 0.f, 0.f));
    const auto moved = sample(true);
    auto data = *lamp->getLight();
    data.enabled = false;
    lamp->setLight(data);
    const auto dark = sample(false);
    std::cout << backend << " node spot surface B on/turned/moved/off=" << on.surface.b << '/' << turned.surface.b
              << '/' << moved.surface.b << '/' << dark.surface.b << ", fog B=" << on.scattering.b << '/'
              << turned.scattering.b << '/' << moved.scattering.b << '/' << dark.scattering.b << '\n';
    require(on.atlas.renderedTiles == 1 && repeat.atlas.reusedTiles == 1 && turned.atlas.renderedTiles == 1 &&
        moved.atlas.renderedTiles == 1 && on.surface.b > dark.surface.b + .05f && moved.surface.b > dark.surface.b + .05f &&
        on.scattering.b > dark.scattering.b + .009f && moved.scattering.b > dark.scattering.b + .009f &&
        std::abs(turned.surface.b - dark.surface.b) < .001f && std::abs(turned.scattering.b - dark.scattering.b) < .001f,
        "turning, moving or disabling the node spot did not update fog, shadows and surfaces together");
    // 全场无网格，关灯和隐藏父节点后只能得到黑底。开启照明时只能由聚光的入射散射产生亮度。
    Scene empty("Only a spot and a local volume");
    auto rig = std::make_unique<SceneNode>("rig");
    auto* parent = rig.get();
    auto beam = std::make_unique<SceneNode>("spot");
    auto* emitter = beam.get();
    SceneLight source;
    source.type = LightType::Spot;
    source.color = {0.f, 0.f, 1.f};
    source.intensity = 12.f;
    source.outerAngle = 32.f;
    beam->getTransform().setLocalPosition({0, 2, 2.8f});
    auto cloud = std::make_unique<SceneNode>("fog");
    cloud->getTransform().setLocalPosition({0, 2, 1});
    cloud->setFogMedium(FogMedium{FogMediumShape::Box, .8f, glm::vec3(1.f), 0.f, 1.f, FogDensityProfile{}});
    require(empty.attach(std::move(rig)) && empty.attach(std::move(beam), parent) && empty.attach(std::move(cloud)),
        "meshless spot setup failed");
    options.analyticFog.extinction = 0.f;
    options.froxelFog.tileSize = 8;
    const auto meshless = [&](bool enabled, bool visible) {
        source.enabled = enabled;
        emitter->setLight(source);
        parent->setVisible(visible);
        beginFrame();
        const auto frame = renderer.renderFrame(empty, camera, options);
        submitFrame();
        require(frame.color && frame.sceneFog == SceneFogStatus::Froxel && frame.froxelFog.localMediaCount == 1 &&
            empty.getMeshNodes().empty() && !renderer.getLastRenderGraphStats().failedPassCount,
            "meshless spot failed to render the fog volume");
        return readPixels(*frame.color)[center].b;
    };
    const float lit = meshless(true, true), disabled = meshless(false, true), hidden = meshless(true, false);
    std::cout << backend << " meshless spot B on/off/hidden=" << lit << '/' << disabled << '/' << hidden << '\n';
    require(lit > .03f && disabled == 0.f && hidden == 0.f, "meshless spot left scattering after switch-off or hide");
}

} // 命名空间 volume_test 结束
