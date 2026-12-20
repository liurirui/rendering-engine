#pragma once

#include "analytic_fog_fixture.h"
#include "shader_include_fixture.h"
#include <iterator>

namespace volume_test {

template<class BeginFrame, class SubmitFrame, class ReadPixels>
void verifyFroxelLocalLighting(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, SubmitFrame submitFrame, ReadPixels readPixels, const std::function<void()>& failClusterFill = {}) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const glm::ivec2 extent{41, 25};
    const auto center = (extent.y / 2) * extent.x + extent.x / 2;
    shader_test::IncludeSources files(backend);
    const auto shaderRoot = files.root / "resources/shaders";
    std::filesystem::create_directories(shaderRoot);
    std::filesystem::copy("resources/shaders", shaderRoot, std::filesystem::copy_options::recursive);
    AssetManager assets(context, files.root.generic_string());
    Renderer renderer(context, assets);
    renderer.resize(extent.x, extent.y);
    Scene scene("Local fog lit by shared clusters");
    Camera camera({0.f, 2.f, 3.f});
    for (int n = 0; n < 8; ++n) {
        auto& outside = *scene.addPointLight({20.f + n, 2.f, 1.f}, {1.f, 1.f, 1.f}, 6.f).getLight();
        outside.range = 1.f;
    }
    auto& pointNode = scene.addPointLight({.45f, 2.f, 1.65f}, {1.f, 0.f, 0.f}, 6.f);
    auto& point = *pointNode.getLight();
    point.attenuation = {1.f, .12f, .06f};
    point.range = 2.35f;
    auto& spotNode = scene.addSpotLight({.3f, 2.f, 1.9f}, {-.3f, 0.f, -1.f}, {0.f, 0.f, 1.f}, 9.f);
    auto& spot = *spotNode.getLight();
    spot.innerAngle = 15.f;
    spot.outerAngle = 31.f;
    spot.range = 2.6f;
    spot.castShadows = false;

    RenderFrameOptions options;
    options.clearColor = {0.f, 0.f, 0.f, 1.f};
    options.localLighting.mode = LocalLightingMode::Fixed;
    options.analyticFog.color = glm::vec3(0.f);
    options.analyticFog.extinction = .31f;
    options.analyticFog.maxDistance = 5.f;
    options.froxelFog.enabled = true;
    options.froxelFog.tileSize = 1;
    auto& local = options.froxelFog.localLighting;
    local.enabled = true;

    const auto render = [&](FroxelLocalLightingStatus wanted, FroxelDirectionalLightingStatus directional, unsigned failures = 0) {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        submitFrame();
        require(frame.color && frame.sceneFog == SceneFogStatus::Froxel && frame.froxelFog.localLighting == wanted &&
            frame.froxelFog.directionalLighting == directional && renderer.getLastRenderGraphStats().failedPassCount == failures,
            "froxel local lighting did not publish the expected stage");
        require(frame.localLights.applied == LocalLightingMode::Fixed && frame.localLights.clippedPointLights == 1,
            "volume-only clustering changed the surface lighting path");
        return glm::vec3(readPixels(*frame.color)[center]);
    };

    // 这两个灯都挂在根下。参考值从局部参数独立计算，不读取渲染器的灯表。
    const auto sampleLight = [](const SceneNode& node, glm::vec3 position) {
        const auto& light = *node.getLight();
        const auto offset = position - node.getTransform().localPosition();
        const float distance = glm::length(offset);
        if (!(distance > .001f && distance < light.range)) return glm::vec3(0.f);
        const float fade = 1.f - std::pow(distance / light.range, 4.f);
        const auto& attenuation = light.attenuation;
        const float denominator = attenuation.x + attenuation.y * distance + attenuation.z * distance * distance;
        float cone = 1.f;
        if (light.type == LightType::Spot) {
            const float cosine = glm::dot(offset / distance, glm::normalize(light.direction));
            const float inner = std::cos(glm::radians(light.innerAngle));
            const float outer = std::cos(glm::radians(light.outerAngle));
            cone = glm::smoothstep(outer, inner, cosine);
        }
        return light.color * (light.intensity * fade * fade * cone / (denominator * 12.5663706f));
    };
    const auto expected = [&](unsigned budget, glm::vec3 directional) {
        float previous = 0.f;
        float transmittance = 1.f;
        glm::vec3 radiance(0.f);
        for (unsigned layer = 0; layer < options.froxelFog.depthSlices; ++layer) {
            const float boundary = Camera::nearPlane * std::pow(options.analyticFog.maxDistance / Camera::nearPlane,
                float(layer + 1) / options.froxelFog.depthSlices);
            const glm::vec3 position = camera.position() - glm::vec3(0.f, 0.f, .5f * (boundary + previous));
            const auto pointSource = sampleLight(pointNode, position) * local.scatteringAlbedo;
            const auto spotSource = sampleLight(spotNode, position) * local.scatteringAlbedo;
            const auto first = budget > 0 ? pointSource : glm::vec3(0.f);
            const auto next = budget > 1 || (budget == 1 && first == glm::vec3(0.f)) ? spotSource : glm::vec3(0.f);
            const float segment = std::exp(-options.analyticFog.extinction * (boundary - previous));
            radiance += transmittance * (1.f - segment) * (first + next + directional);
            transmittance *= segment;
            previous = boundary;
        }
        return radiance;
    };

    const auto all = render(FroxelLocalLightingStatus::Clustered, FroxelDirectionalLightingStatus::Disabled);
    const float allError = glm::length(all - expected(local.maxLightsPerVoxel, glm::vec3(0.f)));
    local.maxLightsPerVoxel = 1;
    const auto one = render(FroxelLocalLightingStatus::Clustered, FroxelDirectionalLightingStatus::Disabled);
    const float oneError = glm::length(one - expected(1, glm::vec3(0.f)));
    local.maxLightsPerVoxel = 0;
    const auto bypass = render(FroxelLocalLightingStatus::Disabled, FroxelDirectionalLightingStatus::Disabled);
    std::cout << backend << " clustered fog from ninth point and spot: R/B=" << all.r << '/' << all.b
        << ", budget-one B=" << one.b << ", max RGB errors=" << allError << '/' << oneError << '\n';
    require(all.r > .07f && all.b > .04f && all.b - one.b > .03f && allError < .002f && oneError < .002f &&
        bypass == glm::vec3(0.f), "ninth point or cone scattering did not match the cluster and budget reference");

    // 让横向光锥的轴线穿过第 39 个层边界。锥宽小于相邻中心间距，中心点采样会完全漏光。
    const auto initialPosition = spotNode.getTransform().localPosition();
    const auto initialDirection = spot.direction;
    const auto boundaryDepth = Camera::nearPlane * std::pow(options.analyticFog.maxDistance / Camera::nearPlane, 39.f / 64.f);
    spotNode.getTransform().setLocalPosition({.3f, 2.f, camera.position().z - boundaryDepth});
    spot.direction = {-1.f, 0.f, 0.f};
    spot.innerAngle = 2.75f;
    spot.outerAngle = 4.7f;
    local.maxLightsPerVoxel = 16;
    local.depthSamples = 0; // 下限钳到原有单点。
    const auto missed = render(FroxelLocalLightingStatus::Clustered, FroxelDirectionalLightingStatus::Disabled);
    local.depthSamples = 6;
    const auto shaft = render(FroxelLocalLightingStatus::Clustered, FroxelDirectionalLightingStatus::Disabled);
    // 用均匀的世界距离小步长积分，独立于 GPU 的对数层和层内分段。
    constexpr float step = .0001f;
    double reference = 0.;
    for (int i = 0; i < 50000; ++i) {
        const float depth = (float(i) + .5f) * step;
        const auto position = camera.position() - glm::vec3(0.f, 0.f, depth);
        reference += sampleLight(spotNode, position).b * options.analyticFog.extinction * step *
            std::exp(-options.analyticFog.extinction * depth);
    }
    std::cout << backend << " narrow shaft center/substeps/reference B=" << missed.b << '/' << shaft.b << '/' << reference << '\n';
    require(missed.b < .00001f && reference > .004 && std::abs(shaft.b - reference) < .0006,
        "a narrow shaft crossing a depth boundary was lost or overbright");
    local.depthSamples = 1;
    spotNode.getTransform().setLocalPosition(initialPosition);
    spot.direction = initialDirection;
    spot.innerAngle = 15.f;
    spot.outerAngle = 31.f;

    // 蓝色只来自聚光灯，移出视锥和突然关灯都应立刻回到零，红色点光保持不动。
    local.maxLightsPerVoxel = 16;
    options.froxelFog.temporal.enabled = true;
    options.froxelFog.temporal.jitter = false;
    const auto trackSpot = [&](FroxelTemporalStatus stage) {
        options.time += .02f;
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        submitFrame();
        require(frame.color && frame.sceneFog == SceneFogStatus::Froxel && frame.froxelFog.temporal == stage &&
            frame.froxelFog.localLighting == FroxelLocalLightingStatus::Clustered &&
            !renderer.getLastRenderGraphStats().failedPassCount, "spot history path unavailable");
        return glm::vec3(readPixels(*frame.color)[center]);
    };
    const auto initial = trackSpot(FroxelTemporalStatus::Seeded);
    const auto origin = spotNode.getTransform().localPosition();
    spotNode.getTransform().setLocalPosition({20.f, 2.f, 1.9f});
    const auto moved = trackSpot(FroxelTemporalStatus::Reprojected);
    spotNode.getTransform().setLocalPosition(origin);
    const auto returnedSpot = trackSpot(FroxelTemporalStatus::Reprojected);
    spot.intensity = 0.f;
    const auto off = trackSpot(FroxelTemporalStatus::Reprojected);
    require(glm::length(initial - all) < .001f && glm::length(returnedSpot - all) < .001f &&
        moved.b == 0.f && off.b == 0.f && std::abs(moved.r - all.r) < .001f && std::abs(off.r - all.r) < .001f,
        "moving or disabling the spot retained historical scattering or disturbed the other light");
    std::cout << backend << " temporal spot blue on/moved/returnedSpot/off=" << initial.b << '/' << moved.b << '/'
              << returnedSpot.b << '/' << off.b << '\n';
    spot.intensity = 9.f;
    options.froxelFog.temporal.enabled = false;

    // 红色反照率滤掉排在第一位的蓝灯。两档预算应留下同一盏红灯。
    point.color = {0.f, 0.f, 1.f};
    spot.color = {1.f, 0.f, 0.f};
    local.scatteringAlbedo = {1.f, 0.f, 0.f};
    local.maxLightsPerVoxel = 1;
    const auto redOne = render(FroxelLocalLightingStatus::Clustered, FroxelDirectionalLightingStatus::Disabled);
    local.maxLightsPerVoxel = 2;
    const auto redBoth = render(FroxelLocalLightingStatus::Clustered, FroxelDirectionalLightingStatus::Disabled);
    const float maskedError = glm::length(redOne - expected(1, glm::vec3(0.f)));
    std::cout << backend << " zero-contribution light budget R with one/two slots=" << redOne.r << '/' << redBoth.r
        << ", error=" << maskedError << '\n';
    require(redOne == redBoth && redOne.r > .04f && maskedError < .002f,
        "a zero RGB contribution consumed the local scattering budget");
    point.color = {1.f, 0.f, 0.f};
    spot.color = {0.f, 0.f, 1.f};
    local.scatteringAlbedo = glm::vec3(1.f);

    auto& sun = *scene.addDirectionalLight({0.f, 0.f, -1.f}, {0.f, 1.f, 0.f}, 2.f).getLight();
    sun.directionalShadow.width = 0;
    options.froxelFog.directionalLighting.enabled = true;
    local.maxLightsPerVoxel = 16;
    const auto combined = render(FroxelLocalLightingStatus::Clustered, FroxelDirectionalLightingStatus::Unshadowed);
    const float combinedError = glm::length(combined - expected(16, glm::vec3(0.f, 2.f / 12.5663706f, 0.f)));
    std::cout << backend << " directional and clustered fog RGB=" << combined.r << '/' << combined.g << '/' << combined.b
        << ", error=" << combinedError << '\n';
    require(combined.g > .08f && combinedError < .002f, "directional and local light injection did not accumulate together");
    constexpr auto addressPath = "resources/shaders/lighting/cluster_address.glsl";
    constexpr auto producerPath = "resources/shaders/lighting/cluster_lists.comp";
    const auto readSource = [&](const char* path) {
        std::ifstream file(files.root / path, std::ios::binary);
        require(static_cast<bool>(file), "cluster address regression source is missing");
        return std::string(std::istreambuf_iterator<char>(file), {});
    };
    const auto originalAddress = readSource(addressPath);
    auto address = originalAddress;
    const auto producer = readSource(producerPath);
    const auto previousGraph = renderer.getLastRenderGraphStats();
    // 反转灯表的 Z 排列，同时只让生产端编译失败。新版消费者必须拒绝仍在工作的旧表。
    constexpr std::string_view decode = "rowAndSlice / dimensions.y";
    constexpr std::string_view encode = "cell.z * dimensions.y";
    const auto decodeAt = address.find(decode);
    require(decodeAt != std::string::npos, "cluster address regression could not locate the Z decoder");
    address.replace(decodeAt, decode.size(), "dimensions.z - 1u - rowAndSlice / dimensions.y");
    const auto encodeAt = address.find(encode);
    require(encodeAt != std::string::npos, "cluster address regression could not locate the Z encoder");
    address.replace(encodeAt, encode.size(), "(dimensions.z - 1u - cell.z) * dimensions.y");
    files.write(addressPath, address);
    files.write(producerPath, producer + "\ninvalid_cluster_producer_reload\n");
    auto& shaders = assets.getShaderLibrary();
    shaders.requestReload();
    const auto mismatched = render(FroxelLocalLightingStatus::Unavailable, FroxelDirectionalLightingStatus::Unshadowed);
    const auto fallbackGraph = renderer.getLastRenderGraphStats();
    const float mismatchError = glm::length(mismatched - expected(0, glm::vec3(0.f, 2.f / 12.5663706f, 0.f)));
    require(fallbackGraph.passCount == previousGraph.passCount && fallbackGraph.skippedPassCount == 0 &&
        fallbackGraph.culledPassCount == previousGraph.culledPassCount && mismatchError < .002f,
        "an older but still executing cluster builder was mixed with a reloaded volume consumer");
    files.write(producerPath, producer);
    shaders.requestReload();
    const auto restored = render(FroxelLocalLightingStatus::Clustered, FroxelDirectionalLightingStatus::Unshadowed);
    std::cout << backend << " cluster address reload fallback and restore errors=" << mismatchError << '/'
        << glm::length(restored - combined) << '\n';
    require(restored == combined, "matching cluster contracts did not restore local scattering");

    if (failClusterFill) {
        failClusterFill();
        const auto directOnly = render(FroxelLocalLightingStatus::Unavailable, FroxelDirectionalLightingStatus::Unshadowed, 1);
        const float fallbackError = glm::length(directOnly - expected(0, glm::vec3(0.f, 2.f / 12.5663706f, 0.f)));
        std::cout << backend << " cluster fill failure kept directional fog, error=" << fallbackError << '\n';
        require(fallbackError < .002f, "failed cluster list did not retain directional volume output");
    }

    // 用同一块受第九盏灯照亮的板验证普通前向和加权透明的实际 HDR。
    options.froxelFog.enabled = false;
    const auto panel = addFogReferencePanel(scene, assets);
    const bool weightedAvailable = context.supportsColorAttachmentBlend(TextureFormat::RGBA32_Float);
    const auto captureSurface = [&](bool weighted, LocalLightingMode requested, bool expectedFallback = false) {
        panel->material.opacity = weighted ? .52f : 1.f;
        panel->material.weightedTransparency = weighted;
        options.localLighting.mode = requested;
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        submitFrame();
        const bool expectClustered = requested == LocalLightingMode::Clustered && !expectedFallback;
        require(frame.color && frame.sceneFog == SceneFogStatus::Disabled &&
            frame.weightedTransparencyDraws == (weighted ? 1u : 0u) &&
            frame.localLights.clusteredDraws == (expectClustered ? 1u : 0u) &&
            frame.localLights.fixedDraws == (expectClustered ? 0u : 1u) &&
            frame.localLights.fallback == (expectedFallback ? LocalLightingFallback::ShaderUnavailable : LocalLightingFallback::None) &&
            renderer.getLastRenderGraphStats().failedPassCount == 0, "clustered surface did not publish the expected shader path");
        return readPixels(*frame.color);
    };
    const auto captureSurfaces = [&](LocalLightingMode requested, bool expectedFallback = false) {
        return std::array{captureSurface(false, requested, expectedFallback),
            weightedAvailable ? captureSurface(true, requested, expectedFallback) : std::vector<glm::vec4>{}};
    };
    const auto fixed = captureSurfaces(LocalLightingMode::Fixed);
    const auto clustered = captureSurfaces(LocalLightingMode::Clustered);
    require(clustered[0][center].r - fixed[0][center].r > .04f &&
        (!weightedAvailable || clustered[1][center].r - fixed[1][center].r > .02f),
        "the ninth light did not distinguish the fixed and clustered surface references");
    files.write(addressPath, originalAddress);
    files.write(producerPath, producer + "\ninvalid_cluster_producer_reload\n");
    shaders.requestReload();
    const auto rejected = captureSurfaces(LocalLightingMode::Clustered, true);
    require(rejected == fixed, "surface variants with incompatible cluster addresses did not retain fixed HDR");
    files.write(producerPath, producer);
    shaders.requestReload();
    const auto recovered = captureSurfaces(LocalLightingMode::Clustered);
    require(recovered == clustered, "matching cluster addresses did not restore clustered surface HDR");
    std::cout << backend << " cluster address reload: fixed HDR fallback and clustered HDR recovery, opaque R="
        << rejected[0][center].r << '/' << recovered[0][center].r;
    if (weightedAvailable) std::cout << ", weighted R=" << rejected[1][center].r << '/' << recovered[1][center].r;
    std::cout << '\n';
}

template<class BeginFrame, class SubmitFrame, class ReadPixels>
void verifyFogKeepsSurfaceClusters(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, SubmitFrame submitFrame, ReadPixels readPixels) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const glm::ivec2 extent{31, 25};
    const auto center = (extent.y / 2) * extent.x + extent.x / 2;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(extent.x, extent.y);
    Scene scene("Surface cluster budget with long fog");
    addFogReferencePanel(scene, assets);
    Camera camera({0.f, 2.f, .137f});
    // 远面 1000/2000 时首簇终点分别约为 .14678/.15108 米。蓝灯的包围盒
    // 从 .1484 米开始，只有错误地把表面灯表扩到 2000 米才会抢占唯一索引。
    auto& decoy = *scene.addPointLight({0.f, 2.f, -.0214f}, {0.f, 0.f, 1.f}, 1.f).getLight();
    decoy.range = .01f;
    auto& visible = *scene.addPointLight({0.f, 2.f, .01f}, {1.f, 0.f, 0.f}, 12.f).getLight();
    visible.range = .04f;

    RenderFrameOptions options;
    options.localLighting.mode = LocalLightingMode::Clustered;
    options.localLighting.indexCapacity = 1;
    options.exportOpaqueColor = true;
    options.analyticFog.maxDistance = 2000.f;
    options.analyticFog.extinction = 0.f;
    const auto render = [&](SceneFogStatus wanted) {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        submitFrame();
        require(frame.color && frame.sceneFog == wanted && frame.localLights.applied == LocalLightingMode::Clustered &&
            renderer.getLastRenderGraphStats().failedPassCount == 0, "surface fog isolation test did not render the expected paths");
        return frame;
    };
    const auto withoutFog = render(SceneFogStatus::Disabled);
    const auto pixels = readPixels(*withoutFog.color);
    const auto baselinePasses = renderer.getLastRenderGraphStats().passCount;
    options.froxelFog.enabled = true;
    options.froxelFog.localLighting.enabled = true;
    const auto zeroDensity = readPixels(*render(SceneFogStatus::Disabled).color);
    require(renderer.getLastRenderGraphStats().passCount == baselinePasses, "zero density scheduled a separate fog light grid");
    options.analyticFog.extinction = .05f;
    const auto active = render(SceneFogStatus::Froxel);
    require(active.opaqueColor && active.froxelFog.localLighting == FroxelLocalLightingStatus::Clustered &&
        readPixels(*active.opaqueColor) == pixels && zeroDensity == pixels && pixels[center].r > 2.f,
        "long fog changed the capacity-one surface light list");

    const auto withScattering = readPixels(*active.color);
    require(withScattering != pixels, "fog made no visible change");
    options.sceneSamples = 4;
    options.froxelFog.enabled = false;
    const auto baselineMsaa = render(SceneFogStatus::Disabled);
    require(baselineMsaa.sceneSamples > 1, "MSAA preference was not exercised");
    const auto msaaPixels = readPixels(*baselineMsaa.color);
    const auto baselineMsaaPasses = renderer.getLastRenderGraphStats().passCount;
    options.froxelFog.enabled = true;
    const auto retained = render(SceneFogStatus::Froxel);
    const bool resolvesDepth = context.backend() == RenderBackend::OpenGL;
    require(retained.sceneSamples == (resolvesDepth ? baselineMsaa.sceneSamples : 1) &&
        retained.sceneDepthResolved == resolvesDepth &&
        retained.sceneSampleFallback == (resolvesDepth ? baselineMsaa.sceneSampleFallback : SceneSampleFallback::Fog) &&
        retained.froxelFog.localLighting == FroxelLocalLightingStatus::Clustered && retained.opaqueColor &&
        readPixels(*retained.opaqueColor) == (resolvesDepth ? msaaPixels : pixels),
        "MSAA preference changed the surface light list");
    const auto scattered = readPixels(*retained.color);
    require(scattered != msaaPixels && glm::length(scattered[center] - withScattering[center]) < .0001f,
        "resolved depth lost volume scattering at the receiver");
    options.froxelFog.enabled = false;
    const auto restored = render(SceneFogStatus::Disabled);
    require(restored.sceneSamples == baselineMsaa.sceneSamples && readPixels(*restored.color) == msaaPixels &&
        renderer.getLastRenderGraphStats().passCount == baselineMsaaPasses,
        "disabling volumetric fog failed to restore the original MSAA scene");
    std::cout << backend << " capacity-one surface HDR preserved across MSAA and volume toggles, center R="
        << pixels[center].r << '\n';
}

} // 命名空间 volume_test 结束
