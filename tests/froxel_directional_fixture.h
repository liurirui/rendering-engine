#pragma once

#include "analytic_fog_fixture.h"
#include "mesh_upload_fixture.h"
#include "fog_evidence.h"
#include <Engine/Scene/SceneRendering.h>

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
    mesh->resource = mesh_test::upload(assets, "fog:directional-occluder", geometry);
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
    auto& sunNode = scene.addDirectionalLight(incoming, sunColor, 12.5663706f);
    auto& sun = *sunNode.getLight();
    sun.directionalShadow.width = sun.directionalShadow.height = 256;
    sun.directionalShadow.maxDistance = 7.f;
    sun.directionalShadow.filter = DirectionalShadowFilter::Hard;

    RenderFrameOptions options;
    options.analyticFog.color = glm::vec3(0.f);
    options.analyticFog.extinction = .35f;
    options.analyticFog.maxDistance = 5.f;
    options.froxelFog.tileSize = 1;
    options.froxelFog.directionalLighting.enabled = true;
    options.froxelFog.directionalLighting.scatteringAlbedo = {.8f, .65f, .5f};
    RenderedFrame lastFrame;
    const auto render = [&](bool useFog, FroxelDirectionalLightingStatus lighting, std::uint32_t projections = 0) {
        options.froxelFog.enabled = useFog;
        beginFrame();
        lastFrame = renderer.renderFrame(scene, camera, options);
        const auto& frame = lastFrame;
        submitFrame();
        require(frame.color && frame.sceneFog == (useFog ? SceneFogStatus::Froxel : SceneFogStatus::Disabled) &&
            frame.froxelFog.directionalLighting == lighting && frame.froxelFog.directionalShadowProjections == projections &&
            renderer.getLastRenderGraphStats().failedPassCount == 0,
            "directional fog did not publish the requested stages");
        return glm::vec3(readPixels(*frame.color)[center]);
    };

    const FogEvidence evidence(backend);
    const auto regularOptions = options;
    options.froxelFog.measureGpu = true;
    options.froxelFog.temporal.enabled = true;
    options.froxelFog.temporal.jitter = false;
    sun.directionalShadow.cascadeCount = 1;
    caster->getTransform().setLocalPosition({-5.f, 2.f, 1.f});
    // 每次提交后读回颜色，让后续帧可取出异步时间戳。
    for (int pass = 0; pass < 5; ++pass) render(true, FroxelDirectionalLightingStatus::Shadowed, 1);
    const auto& gpu = lastFrame.froxelFog.gpu;
    if (gpu.available) {
        for (std::size_t stage = 0; stage < gpu.stages.size(); ++stage) {
            const auto& sample = gpu.stages[stage];
            require(sample && std::isfinite(sample->milliseconds) && sample->milliseconds >= 0.0 && sample->framesAgo > 0,
                "froxel phase did not return a finished GPU timestamp");
            std::cout << backend << " fog GPU " << froxelGpuStageText(static_cast<FroxelGpuStage>(stage)) << '='
                << sample->milliseconds << " ms, age=" << sample->framesAgo << '\n';
        }
    }
    if (gpu.available) {
        auto hostInput = extractRenderFrameInput(scene);
        hostInput.historyKey = 0;
        auto hostOptions = options;
        const RenderViewId firstView{31, 1};
        const RenderViewId secondView{32, 1};
        const RenderViewId reusedView{31, 2};
        const auto gpuFrame = [&](RenderViewId view, SceneFogStatus expected) {
            hostOptions.viewId = view;
            beginFrame();
            const auto frame = renderer.renderFrame(hostInput, camera, hostOptions);
            submitFrame();
            require(frame.color && frame.sceneFog == expected && frame.froxelFog.gpu.available,
                "fog profiling did not run through the host scene input");
            readPixels(*frame.color);
            return frame.froxelFog.gpu.stages[static_cast<std::size_t>(FroxelGpuStage::Composite)];
        };
        require(!gpuFrame(firstView, SceneFogStatus::Froxel) && !gpuFrame(secondView, SceneFogStatus::Froxel),
            "first frame of an independent untracked view inherited another view's timing");
        const auto firstTiming = gpuFrame(firstView, SceneFogStatus::Froxel);
        const auto secondTiming = gpuFrame(secondView, SceneFogStatus::Froxel);
        require(firstTiming && secondTiming && firstTiming->framesAgo == 1 && secondTiming->framesAgo == 1,
            "alternating host views did not recover their own previous timing");

        hostOptions.froxelFog.imageBudgetBytes = 1;
        const auto beforeFallback = gpuFrame(firstView, SceneFogStatus::Analytic);
        const auto afterFallback = gpuFrame(firstView, SceneFogStatus::Analytic);
        require(beforeFallback && afterFallback && beforeFallback->framesAgo == 1 && afterFallback->framesAgo == 2 &&
            beforeFallback->milliseconds == afterFallback->milliseconds,
            "analytic fallback overwrote the measured froxel composite");
        hostOptions.froxelFog.imageBudgetBytes = options.froxelFog.imageBudgetBytes;

        require(!gpuFrame(reusedView, SceneFogStatus::Froxel), "a new viewport generation inherited old timings");
        renderer.releaseViewHistory(firstView);
        const auto reusedTiming = gpuFrame(reusedView, SceneFogStatus::Froxel);
        require(reusedTiming && reusedTiming->framesAgo == 1, "releasing the old generation cleared the new profile");
        renderer.releaseViewHistory(reusedView);
        require(!gpuFrame(reusedView, SceneFogStatus::Froxel), "closing a viewport kept its GPU profile");
        renderer.releaseViewHistory(reusedView);
        renderer.releaseViewHistory(secondView);
        std::cout << backend << " fog GPU host view ages=" << firstTiming->framesAgo << '/' << secondTiming->framesAgo
            << ", kept froxel composite through analytic ages=" << beforeFallback->framesAgo << '/' << afterFallback->framesAgo
            << ", new generation age=" << reusedTiming->framesAgo << '\n';
    }
    options.froxelFog.measureGpu = false;
    options.froxelFog.temporal.enabled = false;
    options.froxelFog.debugSlice = (std::numeric_limits<std::uint32_t>::max)();
    const float sigma = options.analyticFog.extinction;
    const float finalTransmittance = std::exp(-sigma * options.analyticFog.maxDistance);
    constexpr float centerSource = .8f;
    struct SliceCheck {
        FroxelDebugView mode;
        const char* filename;
        float centerRed;
    };
    const std::array slices{
        SliceCheck{FroxelDebugView::Density, "density", sigma / (1.f + sigma)},
        SliceCheck{FroxelDebugView::Source, "source", 1.f - std::exp(-centerSource)},
        SliceCheck{FroxelDebugView::Scattering, "scattering", 1.f - std::exp(-centerSource * (1.f - finalTransmittance))},
        SliceCheck{FroxelDebugView::Transmittance, "transmittance", finalTransmittance}
    };
    for (const auto& slice : slices) {
        options.froxelFog.debugView = slice.mode;
        render(true, FroxelDirectionalLightingStatus::Shadowed, 1);
        const auto* diagnostic = lastFrame.froxelDebugColor;
        require(diagnostic && diagnostic->width() == extent.x && diagnostic->height() == extent.y &&
            lastFrame.froxelFog.debugSlice == options.froxelFog.depthSlices - 1 && !lastFrame.froxelFog.gpu.available,
            "froxel debug slice did not publish the last tile grid");
        const auto diagnosticPixels = readPixels(*diagnostic);
        const float error = std::abs(diagnosticPixels[center].r - slice.centerRed);
        std::cout << backend << " fog debug " << slice.filename << " red/reference=" << diagnosticPixels[center].r
            << '/' << slice.centerRed << ", error=" << error << '\n';
        require(error < .002f, "froxel debug slice did not show the actual volume quantity");
        evidence.write(slice.filename, 0, extent, diagnosticPixels, true);
    }
    options.froxelFog.debugView = FroxelDebugView::Transmittance;
    options.froxelFog.debugSlice = 0;
    render(true, FroxelDirectionalLightingStatus::Shadowed, 1);
    const float firstFar = Camera::nearPlane * std::pow(options.analyticFog.maxDistance / Camera::nearPlane,
        1.f / float(options.froxelFog.depthSlices));
    require(lastFrame.froxelDebugColor && lastFrame.froxelFog.debugSlice == 0 &&
        std::abs(readPixels(*lastFrame.froxelDebugColor)[center].r - std::exp(-sigma * firstFar)) < .002f,
        "froxel debug view ignored the requested first depth slice");
    options = regularOptions;
    if (evidence) {
        const glm::ivec2 captureExtent{164, 100};
        renderer.resize(captureExtent.x, captureExtent.y);
        options.froxelFog.enabled = true;
        options.froxelFog.tileSize = 2;
        sun.directionalShadow.cascadeCount = 3;
        for (unsigned frameIndex = 0; frameIndex < 24; ++frameIndex) {
            const float movement = std::sin(3.14159265f * float(frameIndex) / 23.f);
            caster->getTransform().setLocalPosition({-3.4f + 3.2f * movement, 2.f, 1.f});
            beginFrame();
            const auto frame = renderer.renderFrame(scene, camera, options);
            submitFrame();
            require(frame.color && frame.sceneFog == SceneFogStatus::Froxel && frame.froxelFog.directionalShadowProjections == 3,
                "moving fog occluder evidence lost the cascade path");
            evidence.write("moving-occluder", frameIndex, captureExtent, readPixels(*frame.color));
        }
        renderer.resize(extent.x, extent.y);
        options = regularOptions;
    }

    const float transmittance = std::exp(-options.analyticFog.extinction * camera.position().z);
    const auto expectedScattering = [&](float g) {
        const float cosine = incoming.z; // 中心射线的出射方向从接收面指向相机，即 +Z。
        const float denominator = std::pow(1.f + g * g - 2.f * g * cosine, 1.5f);
        return sunColor * options.froxelFog.directionalLighting.scatteringAlbedo *
            ((1.f - transmittance) * (1.f - g * g) / denominator);
    };
    glm::vec3 singleBlockedFog(0.f);
    for (const unsigned cascades : {1u, 3u, 4u}) {
        sun.directionalShadow.cascadeCount = cascades;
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
        // 上帧四级图集已缓存，切换分割后强制进入图集写入路径，单区仍可供表面与雾复用。
        sun.directionalShadow.cascadeCount = 3;
        skipAtlas(true);
        const auto fallback = render(true, FroxelDirectionalLightingStatus::Shadowed, 1);
        skipAtlas(false);
        const auto restored = render(true, FroxelDirectionalLightingStatus::Shadowed, 3);
        const auto reused = render(true, FroxelDirectionalLightingStatus::Shadowed, 3);
        require(glm::length(restored - reused) < .001f, "cached volume and surface shadows diverged after recovery");
        sun.directionalShadow.cascadeCount = 4;
        const float error = glm::length(fallback - singleBlockedFog);
        std::cout << backend << " fog shadow dropped to single projection: RGB error=" << error << '\n';
        require(error < .001f, "volume and surface did not use the same surviving single shadow");
    }

    // 不可创建阴影时仍使用方向散射，以偏置相函数对照独立的 CPU 解析结果。
    sun.directionalShadow.width = 0;
    options.froxelFog.directionalLighting.anisotropy = .45f;
    const auto unshadowedSurface = render(false, FroxelDirectionalLightingStatus::Disabled);
    const auto unshadowedFog = render(true, FroxelDirectionalLightingStatus::Unshadowed);
    const auto unshadowedScatter = unshadowedFog - unshadowedSurface * transmittance;
    const float anisotropicError = glm::length(unshadowedScatter - expectedScattering(.45f));
    std::cout << backend << " fog directional without shadow: anisotropic HG error=" << anisotropicError << '\n';
    require(anisotropicError < .008f, "unshadowed anisotropic fog did not match the expected scattering");

    sun.directionalShadow.width = 256;
    sun.enabled = false;
    sun.intensity = 0.f;
    const auto darkSurface = render(false, FroxelDirectionalLightingStatus::Disabled);
    sun.intensity = 12.5663706f;
    const auto switchedOffSurface = render(false, FroxelDirectionalLightingStatus::Disabled);
    const auto switchedOffFog = render(true, FroxelDirectionalLightingStatus::Unavailable);
    const float offSurfaceError = glm::length(switchedOffSurface - darkSurface);
    const float offFogError = glm::length(switchedOffFog - darkSurface * transmittance);
    sun.enabled = true;
    sun.directionalShadow.width = 0;
    const auto relitSurface = render(false, FroxelDirectionalLightingStatus::Disabled);
    const auto relitFog = render(true, FroxelDirectionalLightingStatus::Unshadowed);
    std::cout << backend << " directional switch off with positive intensity: surface/fog RGB errors="
        << offSurfaceError << '/' << offFogError << '\n';

    sun.color = glm::vec3(1.f);
    sun.intensity = 100000.f;
    options.froxelFog.directionalLighting.scatteringAlbedo = glm::vec3(1.f);
    options.froxelFog.directionalLighting.anisotropy = 0.f;
    // 用黑背景隔离高强度源项，避免表面 HDR 与低精度透射乘积掩盖介质误差。
    for (const auto& node : scene.getRootChildren()) {
        if (node.get() != &sunNode) node->setVisible(false);
    }
    options.clearColor = {0.f, 0.f, 0.f, 1.f};
    const float skyTransmittance = std::exp(-options.analyticFog.extinction * options.analyticFog.maxDistance);
    const auto highFog = render(true, FroxelDirectionalLightingStatus::Unshadowed);
    const glm::vec3 highSource = highFog / (1.f - skyTransmittance);
    const float expectedSource = sun.intensity / 12.5663706f;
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
