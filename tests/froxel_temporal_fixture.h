#pragma once

#include "analytic_fog_fixture.h"

namespace volume_test {

template<class BeginFrame, class SubmitFrame, class ReadPixels>
void verifyFroxelHistory(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, SubmitFrame submitFrame, ReadPixels readPixels, const std::function<void()>& rejectHistory = {},
    const std::function<void()>& rejectFilteredRead = {}) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const glm::ivec2 extent{41, 25};
    const auto center = (extent.y / 2) * extent.x + extent.x / 2;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(extent.x, extent.y);
    Scene scene("Per-view froxel reprojection");
    Camera camera({0.f, 2.f, 3.f});
    auto* sun = static_cast<DirectionLight*>(scene.AddLight(LightType::Direction, {0.f, 0.f, -1.f}, {1.f, 0.f, 0.f}, 2.f));
    sun->shadowSettings.width = 0;

    RenderFrameOptions options;
    options.clearColor = {0.f, 0.f, 0.f, 1.f};
    options.analyticFog.color = glm::vec3(0.f);
    options.analyticFog.extinction = .35f;
    options.analyticFog.maxDistance = 5.f;
    options.froxelFog.enabled = true;
    options.froxelFog.tileSize = 1;
    options.froxelFog.directionalLighting.enabled = true;
    auto& temporal = options.froxelFog.temporal;
    temporal.jitter = false;
    temporal.feedback = .75f;
    const auto draw = [&](FroxelTemporalStatus expected, unsigned failedPasses = 0) {
        options.time += .02f;
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        submitFrame();
        require(frame.color && frame.sceneFog == SceneFogStatus::Froxel && frame.froxelFog.temporal == expected &&
            renderer.getLastRenderGraphStats().failedPassCount == failedPasses, "froxel history did not publish the expected stage");
        return frame;
    };
    const auto capture = [&](FroxelTemporalStatus expected, unsigned failedPasses = 0) {
        const auto frame = draw(expected, failedPasses);
        return std::pair{readPixels(*frame.color)[center].r, frame.froxelFog.imageBytes};
    };
    const auto low = capture(FroxelTemporalStatus::Disabled);
    sun->setIntensity(2.08f);
    const auto high = capture(FroxelTemporalStatus::Disabled);
    sun->setIntensity(2.f);
    temporal.enabled = true;
    const auto seed = capture(FroxelTemporalStatus::Seeded);
    require(seed.first == low.first && seed.second == 2 * low.second, "first fog history did not copy the current source");
    sun->setIntensity(2.08f);
    camera.setPosition({.04f, 2.f, 3.f});
    const auto mixed = capture(FroxelTemporalStatus::Reprojected);
    // 源项变化低于拒绝阈值，均匀雾使中心射线移动后仍有相同解析参考。
    const float expected = glm::mix(high.first, low.first, temporal.feedback);
    const float error = std::abs(mixed.first - expected);
    require(high.first - low.first > .003f && mixed.first > low.first && mixed.first < high.first && error < .00035f,
        "reprojected fog did not apply the expected feedback after camera translation");

    options.viewId.slot = 1;
    const auto independent = capture(FroxelTemporalStatus::Seeded);
    require(independent.first == high.first, "another view inherited the first view's source");
    renderer.releaseViewHistory(options.viewId);
    options.viewId.slot = 0;
    sun->setIntensity(0.f);
    const auto switchedOff = capture(FroxelTemporalStatus::Reprojected);
    require(switchedOff.first == 0.f, "a fully changed light retained historical radiance");

    sun->setIntensity(.01f);
    options.resetMotionHistory = true;
    const auto weakLight = capture(FroxelTemporalStatus::Seeded);
    options.resetMotionHistory = false;
    sun->setIntensity(0.f);
    const auto weakOff = capture(FroxelTemporalStatus::Reprojected);
    require(weakLight.first > .0002f && weakLight.first < .001f && weakOff.first == 0.f,
        "subthreshold illumination survived a complete switch-off");

    sun->setIntensity(2.08f);
    options.resetMotionHistory = true;
    const auto cut = capture(FroxelTemporalStatus::Seeded);
    require(cut.first == high.first, "camera cut did not discard fog history");
    options.resetMotionHistory = false;
    options.froxelFog.tileSize = 2;
    const auto newGrid = capture(FroxelTemporalStatus::Seeded);
    require(newGrid.second < cut.second, "fog history did not reallocate after changing the grid");
    options.froxelFog.imageBudgetBytes = newGrid.second / 2;
    const auto budget = capture(FroxelTemporalStatus::Unavailable);
    require(budget.second == options.froxelFog.imageBudgetBytes && std::abs(budget.first - newGrid.first) < .0001f,
        "the history budget prevented rendering the current volume");

    options.froxelFog.imageBudgetBytes = 128ull * 1024 * 1024;
    const auto recovered = capture(FroxelTemporalStatus::Seeded);
    require(recovered == newGrid, "recovered history did not seed from the surviving volume");
    if (rejectHistory) {
        rejectHistory();
        const auto failed = capture(FroxelTemporalStatus::Unavailable, 1);
        require(std::abs(failed.first - recovered.first) < .0001f, "failed history dispatch contaminated current fog output");
        require(capture(FroxelTemporalStatus::Seeded) == recovered, "after a history failure the next frame reused an invalid slot");
    }

    assets.getShaderLibrary().requestReload();
    require(capture(FroxelTemporalStatus::Seeded) == recovered, "new shader revision inherited old fog history");

    temporal.jitter = true;
    options.resetMotionHistory = true;
    const auto jitterSeed = capture(FroxelTemporalStatus::Seeded);
    options.resetMotionHistory = false;
    const auto jittered = capture(FroxelTemporalStatus::Reprojected);
    require(std::abs(jitterSeed.first - jittered.first) < .0002f,
        "subcell jitter changed the energy of the uniform reference medium");
    std::cout << backend << " froxel temporal source R before/current/filtered=" << low.first << '/' << high.first << '/'
        << mixed.first << ", feedback error=" << error << ", lights off=" << switchedOff.first << ", history budget="
        << budget.second << '/' << newGrid.second << ", weak light off=" << weakLight.first << " -> " << weakOff.first << '\n';

    // 宽视角外侧瓦片的射线更早到达雾距球面，沿水平移动后仍应匹配均匀现态源项的完整画面。
    camera.setVerticalFov(112.f);
    options.froxelFog.tileSize = 8;
    options.analyticFog.maxDistance = 3.25f;
    options.froxelFog.temporal.jitter = false;
    options.froxelFog.temporal.enabled = false;
    camera.setPosition({.46f, 2.f, 3.f});
    const auto wideReference = readPixels(*draw(FroxelTemporalStatus::Disabled).color);
    options.froxelFog.temporal.enabled = true;
    camera.setPosition({-.18f, 2.f, 3.f});
    draw(FroxelTemporalStatus::Seeded);
    camera.setPosition({.46f, 2.f, 3.f});
    const auto wideError = [&](FroxelTemporalStatus history) {
        const auto pixels = readPixels(*draw(history).color);
        float error = 0.f;
        for (std::size_t i = 0; i < wideReference.size(); ++i)
            error = (std::max)(error, glm::length(glm::vec3(pixels[i] - wideReference[i])));
        return error;
    };
    const float edgeError = wideError(FroxelTemporalStatus::Reprojected);
    require(edgeError < .0007f, "wide translated view reused history beyond the old column's fog distance");

    // 横向平移覆盖全部八个子格相位，均匀源的雾距边缘应与固定积分段一致。
    options.froxelFog.temporal.jitter = true;
    options.resetMotionHistory = true;
    camera.setPosition({-.18f, 2.f, 3.f});
    float jitteredEdgeError = wideError(FroxelTemporalStatus::Seeded);
    options.resetMotionHistory = false;
    for (int step = 1; step <= 8; ++step) {
        camera.setPosition({-.18f + .08f * step, 2.f, 3.f});
        jitteredEdgeError = (std::max)(jitteredEdgeError, wideError(FroxelTemporalStatus::Reprojected));
    }
    std::cout << backend << " froxel temporal jittered wide fog edge maximum RGB error=" << jitteredEdgeError << '\n';
    require(jitteredEdgeError < .0007f, "subcell jitter changed valid support at the fog distance edge");
    // 中心雾列恰好擦过盒的右侧。停机后完整读取两个八相周期，照明抖动不能改变消光。
    const auto savedOptions = options;
    const auto savedIntensity = sun->getIntensity();
    renderer.resize(72, 56);
    camera.setVerticalFov(45.f);
    options.clearColor = glm::vec4(1.f);
    options.analyticFog.extinction = 0.f;
    auto slab = std::make_unique<SceneNode>("Stationary fog boundary");
    auto* edge = slab.get();
    slab->getTransform().setLocalPosition({-1.f, 0.f, -2.f});
    slab->getTransform().setLocalScale({1.f, 1.f, .5f});
    require(scene.attach(std::move(slab)), "fog boundary fixture could not attach");
    float worstJitter = 0.f;
    for (bool soft : {false, true}) {
        edge->setFogMedium(FogMedium{FogMediumShape::Box, 1.f, glm::vec3(1.f), soft ? .85f : 0.f,
            2.5f, FogDensityProfile{soft ? .42f : 0.f}});
        camera.setPosition(glm::vec3(0.f));
        sun->setIntensity(0.f);
        temporal.enabled = false;
        const auto reference = readPixels(*draw(FroxelTemporalStatus::Disabled).color);
        const auto probe = 28 * 72 + (soft ? 27 : 35);
        require(reference[probe].r < .94f, "stationary fog boundary missed the probe");
        temporal.enabled = true;
        sun->setIntensity(6.f);
        camera.setPosition({-.04f, 0.f, 0.f});
        draw(FroxelTemporalStatus::Seeded);
        camera.setPosition(glm::vec3(0.f));
        const auto lit = readPixels(*draw(FroxelTemporalStatus::Reprojected).color);
        require(lit[probe].r > reference[probe].r + .01f, "stationary fog did not receive light");
        sun->setIntensity(0.f);
        float low = 1.f, high = 0.f, error = 0.f;
        for (int phase = 0; phase < 16; ++phase) {
            const auto pixels = readPixels(*draw(FroxelTemporalStatus::Reprojected).color);
            low = (std::min)(low, pixels[probe].r);
            high = (std::max)(high, pixels[probe].r);
            for (std::size_t i = 0; i < reference.size(); ++i)
                error = (std::max)(error, glm::length(glm::vec3(pixels[i] - reference[i])));
        }
        std::cout << backend << " stationary fog soft=" << soft << " 16 frames reference/min/max/error="
                  << reference[probe].r << '/' << low << '/' << high << '/' << error << '\n';
        worstJitter = (std::max)(worstJitter, error);
    }
    require(worstJitter < .001f, "subcell jitter changed stationary local fog or retained switched-off lighting");
    edge->setVisible(false);
    renderer.resize(extent.x, extent.y);
    options = savedOptions;
    sun->setIntensity(savedIntensity);
    options.froxelFog.temporal.jitter = false;

    // 只保留局部介质，接收面位于积分段中间。过滤历史为纯存储图像，部分段合成仍有消光和累计散射。
    camera.setVerticalFov(45.f);
    camera.setPosition({0.f, 2.f, 3.f});
    options.froxelFog.tileSize = 1;
    options.analyticFog.maxDistance = 5.f;
    options.analyticFog.extinction = 0.f;
    addFogReferencePanel(scene, assets);
    auto medium = std::make_unique<SceneNode>("History fallback local medium");
    medium->getTransform().setLocalPosition({0.f, 2.f, 1.f});
    medium->getTransform().setLocalScale({4.f, 4.f, 4.f});
    medium->setFogMedium(FogMedium{FogMediumShape::Box, .65f, {.55f, .12f, .07f}});
    auto* moving = medium.get();
    require(scene.attach(std::move(medium)), "local fog history volume did not attach");
    options.froxelFog.temporal.enabled = false;
    const auto localRaw = capture(FroxelTemporalStatus::Disabled);
    options.froxelFog.temporal.enabled = true;
    const auto localSeed = capture(FroxelTemporalStatus::Seeded);
    const auto localReprojected = capture(FroxelTemporalStatus::Reprojected);
    const float partialError = std::abs(localReprojected.first - localRaw.first);
    require(localRaw.first > .1f && std::abs(localSeed.first - localRaw.first) < .0005f && partialError < .0005f,
        "current extinction and integrated history did not reconstruct the partial local segment");
    if (rejectFilteredRead) {
        rejectFilteredRead();
        const auto localFallback = capture(FroxelTemporalStatus::Unavailable);
        require(localFallback.first == localRaw.first,
            "optional filtered storage access lost or changed local-only fog during the current-volume fallback");
        require(capture(FroxelTemporalStatus::Seeded) == localSeed, "invalid filtered storage result became published history");
    }
    // 先记录同一组位姿的无历史输出。平移后停机，再移动介质、关灯和切镜，逐帧核对亮度。
    moving->setFogMedium(FogMedium{FogMediumShape::Sphere, 1.5f, {.9f, .85f, .8f}, .45f, 2.f,
        FogDensityProfile{.55f, {}, 0.f}});
    moving->getTransform().setLocalScale({.7f, .6f, .22f});
    options.froxelFog.tileSize = 8;
    const auto pose = [&](int frame) {
        camera.setPosition({.04f * (std::min)(frame, 4), 2.f, frame == 10 ? 3.6f : 3.f});
        moving->getTransform().setLocalPosition({frame < 7 ? 0.f : .3f, 2.f, frame < 7 ? 1.f : 1.16f});
        sun->setIntensity(frame == 9 ? 0.f : 5.f);
    };
    temporal.enabled = false;
    std::vector<float> baseline;
    for (int i = 0; i <= 10; ++i) {
        pose(i);
        baseline.push_back(capture(FroxelTemporalStatus::Disabled).first);
    }
    temporal.enabled = true;
    float maximum = 0.f;
    for (int i = 0; i <= 10; ++i) {
        pose(i);
        options.resetMotionHistory = i == 10;
        const float value = capture(i == 0 || i == 10 ? FroxelTemporalStatus::Seeded : FroxelTemporalStatus::Reprojected).first;
        maximum = (std::max)(maximum, std::abs(value - baseline[i]));
        if (i == 9) require(std::abs(value - baseline[i]) < .001f, "moving local fog retained switched-off light");
    }
    require(std::abs(baseline[8] - baseline[9]) > .015f && maximum < .004f,
        "moving fog lost directional illumination or drifted with history");
    std::cout << backend << " moving local fog history error=" << maximum << ", light on/off="
              << baseline[8] << '/' << baseline[9] << '\n';
    std::cout << backend << " froxel temporal wide fog edge maximum RGB error=" << edgeError
        << ", local partial segment error=" << partialError << '\n';
}

} // 命名空间 volume_test 结束
