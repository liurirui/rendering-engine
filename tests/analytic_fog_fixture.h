#pragma once

#include "compute_buffer_fixture.h"
#include "mesh_upload_fixture.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iostream>
#include <limits>

namespace volume_test {

inline std::shared_ptr<realtimerenderingengine::MaterialAsset> addFogReferencePanel(realtimerenderingengine::Scene& scene,
    realtimerenderingengine::AssetManager& assets) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    MeshAsset mesh;
    mesh.hasNormals = true;
    for (const auto& corner : std::array{glm::vec2(-1.25f, -.95f), glm::vec2(1.25f, -.95f),
        glm::vec2(1.25f, .95f), glm::vec2(-1.25f, .95f)}) {
        MeshVertex vertex{};
        vertex.position = {corner.x, corner.y + 2.f, 0.f};
        vertex.normal = {0.f, 0.f, 1.f};
        mesh.vertices.push_back(vertex);
        mesh.localBounds.encapsulate(vertex.position);
    }
    mesh.indices = {0, 1, 2, 0, 2, 3};
    auto panel = std::make_unique<Mesh>();
    panel->resource = mesh_test::upload(assets, "fog:reference-panel", mesh);
    require(panel->resource != nullptr, "analytic fog reference panel could not upload");
    panel->localBounds = mesh.localBounds;
    panel->hasNormals = true;
    panel->castShadows = false;
    const auto material = std::make_shared<MaterialAsset>();
    material->material.emissiveColor = {1.8f, .22f, .04f};
    panel->materialAsset = material;
    auto node = std::make_unique<SceneNode>("Reference opaque panel");
    node->addMesh(std::move(panel));
    require(scene.attach(std::move(node)), "analytic fog reference panel could not attach");
    return material;
}

template<class BeginFrame, class EndFrame, class ReadPixels>
void verifyAnalyticFog(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, EndFrame endFrame, ReadPixels readPixels, const std::function<void()>& failFog = {}) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const glm::ivec2 extent(121, 79);
    Camera camera({0.f, 2.f, 3.f});
    const auto cameraView = camera.getView(float(extent.x) / extent.y);
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(extent.x, extent.y);
    Scene scene("Analytic fog reference");
    addFogReferencePanel(scene, assets);

    RenderFrameOptions options;
    options.clearColor = {.08f, .12f, .24f, .65f};
    options.captureSceneHistory = true;
    options.exportSceneDepth = true;
    options.exportOpaqueColor = true;
    const auto render = [&](SceneFogStatus expected) {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && frame.sceneFog == expected && renderer.getLastRenderGraphStats().failedPassCount == 0,
            "analytic fog frame did not publish the expected status and HDR");
        return frame;
    };
    const auto noFog = render(SceneFogStatus::Disabled);
    require(noFog.sceneDepth && noFog.currentSceneHistory && noFog.opaqueColor, "analytic fog fixture lacks depth or history");
    const auto original = readPixels(*noFog.color);
    const auto originalHistory = readPixels(*noFog.currentSceneHistory);
    const auto index = [&](glm::ivec2 pixel) { return pixel.y * extent.x + pixel.x; };
    const glm::ivec2 center{60, 39}, edge{84, 51}, high{60, 60}, low{60, 18}, background{114, 71};
    require(std::abs(originalHistory[index(center)].a - 3.f) < .0003f && originalHistory[index(background)].a == 0.f,
        "analytic fog reference did not place opaque geometry at the predicted depth");

    auto& fog = options.analyticFog;
    fog.enabled = true;
    fog.extinction = 0.f;
    require(readPixels(*render(SceneFogStatus::Disabled).color) == original, "zero extinction changed the scene");
    fog.extinction = .21f;
    fog.color = {.35f, .65f, 1.2f};
    fog.maxDistance = 7.f;
    fog.referenceHeight = 1.f;
    const auto compare = [&](const std::vector<glm::vec4>& baseline, const RenderedFrame& frame, const char* kind) {
        const auto pixels = readPixels(*frame.color);
        require(frame.opaqueColor && frame.currentSceneHistory && readPixels(*frame.opaqueColor) == baseline,
            "fog entered the exported opaque reflection source or lost temporal depth");
        const auto history = readPixels(*frame.currentSceneHistory);
        float worstError = 0.f;
        for (const auto pixel : {center, edge, high, low, background}) {
            const auto i = index(pixel);
            const bool sky = pixel == background;
            const glm::vec2 ndc = (glm::vec2(pixel) + .5f - options.jitterPixels) / glm::vec2(extent) * 2.f - 1.f;
            const auto world = cameraView.worldPointFromNdc(glm::vec3(ndc, 0.f));
            require(world.has_value(), "analytic fog reference ray is invalid");
            const auto direction = glm::normalize(glm::dvec3(*world - camera.position()));
            const double surfaceDistance = -double(camera.position().z) / direction.z;
            const double distance = sky ? fog.maxDistance : (std::min)(surfaceDistance, double(fog.maxDistance));
            // 均匀介质用 exp(−σt·d)。高度介质用中点数值积分作为独立参考。
            double opticalDepth = fog.extinction * distance;
            if (fog.heightFalloff > 0.f) {
                constexpr int steps = 1024;
                const double step = distance / steps;
                opticalDepth = 0.0;
                for (int sample = 0; sample < steps; ++sample) {
                    const double height = camera.position().y + (sample + .5) * step * direction.y;
                    opticalDepth += step * fog.extinction * std::exp(-fog.heightFalloff * (height - fog.referenceHeight));
                }
            }
            const float transmittance = float(std::exp(-opticalDepth));
            const auto expected = glm::vec3(baseline[i]) * transmittance + fog.color * (1.f - transmittance);
            worstError = (std::max)(worstError, glm::length(glm::vec3(pixels[i]) - expected));
            require(std::abs(history[i].a - (sky ? 0.f : 3.f)) < .0003f && pixels[i].a == baseline[i].a,
                "analytic fog modified surface depth or destination alpha");
        }
        std::cout << backend << " " << kind << " fog max RGB error=" << worstError << ", center red="
                  << pixels[index(center)].r << ", sky blue=" << pixels[index(background)].b << '\n';
        require(worstError < .0008f, "analytic fog disagreed with the CPU extinction integral");
    };
    compare(original, render(SceneFogStatus::Analytic), "uniform");
    fog.heightFalloff = .65f;
    compare(original, render(SceneFogStatus::Analytic), "height");
    options.jitterPixels = {.43f, -.35f};
    fog.enabled = false;
    const auto jitteredReference = readPixels(*render(SceneFogStatus::Disabled).color);
    fog.enabled = true;
    fog.maxDistance = 2.f;
    compare(jitteredReference, render(SceneFogStatus::Analytic), "height with jitter and ray limit");

    options.jitterPixels = glm::vec2(0.f);
    fog.extinction = std::numeric_limits<float>::quiet_NaN();
    require(readPixels(*render(SceneFogStatus::InvalidSettings).color) == original, "invalid extinction altered the scene");
    fog.extinction = .21f;
    if (failFog) {
        options.bloom.enabled = true;
        fog.enabled = false;
        const auto fallbackBloom = readPixels(*render(SceneFogStatus::Disabled).color);
        fog.enabled = true;
        failFog();
        const auto failedFrame = render(SceneFogStatus::Unavailable);
        require(failedFrame.sceneDepth && failedFrame.currentSceneHistory && failedFrame.opaqueColor &&
            readPixels(*failedFrame.color) == fallbackBloom && readPixels(*failedFrame.opaqueColor) == original &&
            readPixels(*failedFrame.currentSceneHistory) == originalHistory,
            "failed fog draw damaged original HDR, selective bloom or depth");
        require(readPixels(*render(SceneFogStatus::Analytic).color) != fallbackBloom,
            "analytic fog did not recover after preparation failure");
        options.bloom.enabled = false;
        std::cout << backend << " native analytic fog preparation failure preserved HDR, bloom and depth; next frame recovered\n";
    }
    const auto reference = readPixels(*render(SceneFogStatus::Analytic).color);
    options.sceneSamples = 4;
    fog.enabled = false;
    const auto msaa = render(SceneFogStatus::Disabled);
    const auto resolved = readPixels(*msaa.color);
    fog.enabled = true;
    const auto withFog = render(SceneFogStatus::Analytic);
    require(withFog.requestedSceneSamples == 4 && withFog.sceneDepth && reference != original,
        "MSAA preference suppressed analytic fog or lost the sampleable depth");
    const auto fogged = readPixels(*withFog.color);
    if (context.backend() == RenderBackend::OpenGL) {
        require(msaa.sceneSamples > 1 && withFog.sceneSamples == msaa.sceneSamples && withFog.sceneDepthResolved &&
            withFog.opaqueColor && withFog.sceneSampleFallback == msaa.sceneSampleFallback,
            "analytic fog disabled OpenGL MSAA");
        // 解析后的不透明 HDR 必须保留亚像素覆盖。雾后的内部与背景再分别按真实深度对照。
        const auto opaque = readPixels(*withFog.opaqueColor);
        const auto partial = std::count_if(opaque.begin(), opaque.end(), [&](const auto& pixel) {
            return pixel.r > original[index(background)].r + .01f && pixel.r < original[index(center)].r - .01f;
        });
        require(opaque == resolved && partial > 0 && opaque != original, "fog lost MSAA edge coverage");
        for (const auto i : {index(center), index(background)})
            require(glm::length(fogged[i] - reference[i]) < .0001f, "fog lost resolved surface or background depth");
        std::cout << backend << " MSAA + fog partial coverage pixels=" << partial << '\n';
    } else {
        require(withFog.sceneSamples == 1 && withFog.sceneSampleFallback == SceneSampleFallback::Fog &&
            fogged == reference, "analytic fog fallback changed the reference image");
    }
    fog.extinction = 0.f;
    const auto resumed = render(SceneFogStatus::Disabled);
    require(resumed.sceneSamples == msaa.sceneSamples && resumed.sceneSampleFallback == msaa.sceneSampleFallback &&
        readPixels(*resumed.color) == resolved, "zero extinction did not restore MSAA");
    fog.extinction = -1.f;
    require(render(SceneFogStatus::InvalidSettings).sceneSamples == msaa.sceneSamples, "invalid fog stole MSAA");
    std::cout << backend << " analytic fog capability check scene samples=" << msaa.sceneSamples << '\n';

    options.sceneSamples = 1;
    options.bloom.enabled = true;
    fog.enabled = false;
    const auto withBloom = readPixels(*render(SceneFogStatus::Disabled).color);
    require(withBloom[index(center)].r > original[index(center)].r, "reference panel did not contribute selective bloom");
    fog.enabled = true;
    fog.color = {1.5f, .8f, .3f};
    fog.extinction = 100.f;
    fog.heightFalloff = 0.f;
    const auto fogBloom = readPixels(*render(SceneFogStatus::Analytic).color);
    options.bloom.enabled = false;
    const auto fogAlone = readPixels(*render(SceneFogStatus::Analytic).color);
    float bloomError = 0.f;
    // 选择性 Bloom 只比较辐亮度。现有后处理会把输出 alpha 置为一。
    for (std::size_t i = 0; i < fogBloom.size(); ++i)
        bloomError = (std::max)(bloomError, glm::length(glm::vec3(fogBloom[i]) - glm::vec3(fogAlone[i])));
    std::cout << backend << " dense analytic fog selective-bloom RGB difference=" << bloomError << '\n';
    require(bloomError <= .000001f, "fully extinct panel or scattered light leaked into selective bloom");
}

} // 命名空间 volume_test 结束
