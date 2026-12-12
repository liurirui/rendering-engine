#pragma once

#include "analytic_fog_fixture.h"

namespace volume_test {

inline realtimerenderingengine::SceneNode* addFogOccluder(realtimerenderingengine::Scene& scene,
    realtimerenderingengine::AssetManager& assets) {
    using namespace realtimerenderingengine;
    MeshAsset geometry;
    geometry.hasNormals = true;
    for (const auto& corner : std::array{glm::vec2(-.45f, -.8f), glm::vec2(.45f, -.8f),
        glm::vec2(.45f, .8f), glm::vec2(-.45f, .8f)}) {
        MeshVertex vertex{};
        vertex.position = {corner, 0.f};
        vertex.normal = {0.f, 0.f, 1.f};
        geometry.vertices.push_back(vertex);
        geometry.localBounds.encapsulate(vertex.position);
    }
    geometry.indices = {0, 1, 2, 0, 2, 3};
    auto mesh = std::make_unique<Mesh>();
    mesh->resource = assets.loadMeshResource("fog:directional-occluder", geometry);
    compute_test::require(mesh->resource != nullptr, "fog occluder could not upload");
    mesh->localBounds = geometry.localBounds;
    mesh->hasNormals = true;
    mesh->materialAsset = std::make_shared<MaterialAsset>();
    mesh->materialAsset->material.doubleSided = true;
    auto node = std::make_unique<SceneNode>("Directional fog occluder");
    auto* caster = node.get();
    node->addMesh(std::move(mesh));
    compute_test::require(scene.attach(std::move(node)), "fog occluder could not attach");
    return caster;
}

template<class BeginFrame, class SubmitFrame, class ReadPixels>
void verifyFroxelDirectionalLighting(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, SubmitFrame submitFrame, ReadPixels readPixels, const std::function<void(bool)>& skipAtlas = {}) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const glm::ivec2 extent{41, 25};
    const auto center = (extent.y / 2) * extent.x + extent.x / 2;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(extent.x, extent.y);
    Scene scene("Directional shadow through fog");
    addFogReferencePanel(scene, assets);
    auto* caster = addFogOccluder(scene, assets);
    Camera camera({0.f, 2.f, 3.f});
    const glm::vec3 sunColor{1.f, .75f, .55f};
    const glm::vec3 incoming = glm::normalize(glm::vec3(1.f, 0.f, -1.f));
    auto* sun = static_cast<DirectionLight*>(scene.AddLight(LightType::Direction, incoming, sunColor, 12.5663706f));
    sun->shadowSettings.width = sun->shadowSettings.height = 256;
    sun->shadowSettings.maxDistance = 7.f;
    sun->shadowSettings.filter = DirectionalShadowFilter::Hard;

    RenderFrameOptions options;
    options.analyticFog.color = glm::vec3(0.f);
    options.analyticFog.extinction = .35f;
    options.analyticFog.maxDistance = 5.f;
    options.froxelFog.tileSize = 1;
    options.froxelFog.directionalLighting.enabled = true;
    options.froxelFog.directionalLighting.scatteringAlbedo = {.8f, .65f, .5f};
    const auto render = [&](bool useFog, FroxelDirectionalLightingStatus lighting, std::uint32_t projections = 0) {
        options.froxelFog.enabled = useFog;
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        submitFrame();
        require(frame.color && frame.sceneFog == (useFog ? SceneFogStatus::Froxel : SceneFogStatus::Disabled) &&
            frame.froxelFog.directionalLighting == lighting && frame.froxelFog.directionalShadowProjections == projections &&
            renderer.getLastRenderGraphStats().failedPassCount == 0,
            "directional fog did not publish the requested stages");
        return glm::vec3(readPixels(*frame.color)[center]);
    };

    const float transmittance = std::exp(-options.analyticFog.extinction * camera.position().z);
    const auto expectedScattering = [&](float g) {
        const float cosine = incoming.z; // 中心射线的出射方向从接收面指向相机，即 +Z。
        const float denominator = std::pow(1.f + g * g - 2.f * g * cosine, 1.5f);
        return sunColor * options.froxelFog.directionalLighting.scatteringAlbedo *
            ((1.f - transmittance) * (1.f - g * g) / denominator);
    };
    glm::vec3 singleBlockedFog(0.f);
    for (const unsigned cascades : {1u, 3u, 4u}) {
        sun->shadowSettings.cascadeCount = cascades;
        caster->getTransform().setLocalPosition({-5.f, 2.f, 1.f});
        const auto openSurface = render(false, FroxelDirectionalLightingStatus::Disabled);
        const auto openFog = render(true, FroxelDirectionalLightingStatus::Shadowed, cascades);
        const auto openScatter = openFog - openSurface * transmittance;
        const float error = glm::length(openScatter - expectedScattering(0.f));

        // 光沿 +X、-Z 传播。板从屏幕外移到中心射线的上游，中心可见物体仍在 z=0。
        caster->getTransform().setLocalPosition({-1.f, 2.f, 1.f});
        const auto blockedSurface = render(false, FroxelDirectionalLightingStatus::Disabled);
        const auto blockedFog = render(true, FroxelDirectionalLightingStatus::Shadowed, cascades);
        if (cascades == 1) singleBlockedFog = blockedFog;
        const auto blockedScatter = blockedFog - blockedSurface * transmittance;
        std::cout << backend << " fog shadow cascades=" << cascades << ": surface R=" << openSurface.r << '/' << blockedSurface.r
            << ", scattering R=" << openScatter.r << '/' << blockedScatter.r << ", unblocked HG error=" << error << '\n';
        require(error < .008f && openSurface.r - blockedSurface.r > .1f && openScatter.r - blockedScatter.r > .04f,
            "the shared shadow did not darken both the surface and participating medium");
    }

    if (skipAtlas) {
        skipAtlas(true);
        const auto fallback = render(true, FroxelDirectionalLightingStatus::Shadowed, 1);
        skipAtlas(false);
        const float error = glm::length(fallback - singleBlockedFog);
        std::cout << backend << " fog shadow dropped to single projection: RGB error=" << error << '\n';
        require(error < .001f, "volume and surface did not use the same surviving single shadow");
    }

    // 不可创建阴影时仍使用方向散射，以偏置相函数对照独立的 CPU 解析结果。
    sun->shadowSettings.width = 0;
    options.froxelFog.directionalLighting.anisotropy = .45f;
    const auto unshadowedSurface = render(false, FroxelDirectionalLightingStatus::Disabled);
    const auto unshadowedFog = render(true, FroxelDirectionalLightingStatus::Unshadowed);
    const auto unshadowedScatter = unshadowedFog - unshadowedSurface * transmittance;
    const float anisotropicError = glm::length(unshadowedScatter - expectedScattering(.45f));
    std::cout << backend << " fog directional without shadow: anisotropic HG error=" << anisotropicError << '\n';
    require(anisotropicError < .008f, "unshadowed anisotropic fog did not match the expected scattering");

    sun->shadowSettings.width = 256;
    sun->Switch = false;
    sun->setIntensity(0.f);
    const auto darkSurface = render(false, FroxelDirectionalLightingStatus::Disabled);
    sun->setIntensity(12.5663706f);
    const auto switchedOffSurface = render(false, FroxelDirectionalLightingStatus::Disabled);
    const auto switchedOffFog = render(true, FroxelDirectionalLightingStatus::Unavailable);
    const float offSurfaceError = glm::length(switchedOffSurface - darkSurface);
    const float offFogError = glm::length(switchedOffFog - darkSurface * transmittance);
    sun->Switch = true;
    sun->shadowSettings.width = 0;
    const auto relitSurface = render(false, FroxelDirectionalLightingStatus::Disabled);
    const auto relitFog = render(true, FroxelDirectionalLightingStatus::Unshadowed);
    std::cout << backend << " directional switch off with positive intensity: surface/fog RGB errors="
        << offSurfaceError << '/' << offFogError << '\n';

    sun->setColor(glm::vec3(1.f));
    sun->setIntensity(100000.f);
    options.froxelFog.directionalLighting.scatteringAlbedo = glm::vec3(1.f);
    options.froxelFog.directionalLighting.anisotropy = 0.f;
    // 用黑背景隔离高强度源项，避免表面 HDR 与低精度透射乘积掩盖介质误差。
    for (const auto& node : scene.getRootChildren()) node->setVisible(false);
    options.clearColor = {0.f, 0.f, 0.f, 1.f};
    const float skyTransmittance = std::exp(-options.analyticFog.extinction * options.analyticFog.maxDistance);
    const auto highFog = render(true, FroxelDirectionalLightingStatus::Unshadowed);
    const glm::vec3 highSource = highFog / (1.f - skyTransmittance);
    const float expectedSource = sun->getIntensity() / 12.5663706f;
    // 将解析源项直接送入同一体积积分路径。两次读回经历相同的半精度写入和合成。
    options.froxelFog.directionalLighting.enabled = false;
    options.analyticFog.color = glm::vec3(expectedSource);
    const auto highReference = render(true, FroxelDirectionalLightingStatus::Disabled);
    std::cout << backend << " high directional source=" << highSource.r << ", analytic source=" << expectedSource
        << ", volume reference RGB error=" << glm::length(highFog - highReference) << '\n';
    require(offSurfaceError == 0.f && offFogError < .003f && relitSurface == unshadowedSurface && relitFog == unshadowedFog,
        "the same directional switch did not stop and restore light on surfaces and in fog");
    require(highFog == highReference, "representable intense directional source did not match its analytic volume reference");
}

} // 命名空间 volume_test 结束
