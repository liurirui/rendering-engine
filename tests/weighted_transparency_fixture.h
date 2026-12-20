#pragma once

#include "compute_buffer_fixture.h"
#include "mesh_upload_fixture.h"
#include "shader_include_fixture.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>

namespace surface_test {

template<class BeginFrame, class EndFrame, class ReadPixels>
void verifyWeightedTransparency(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, EndFrame endFrame, ReadPixels readPixels, const std::function<void()>& rejectAccumulation = {},
    const std::function<void()>& failComposite = {}, bool expectHalfScene = false) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const glm::ivec2 extent(79, 53);
    const Camera camera({0.f, 0.f, 3.f});
    Scene scene("Weighted particles and sorted glass");
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(extent.x, extent.y);

    MeshAsset quad;
    quad.hasNormals = true;
    for (const auto xy : {glm::vec2(-1, -1), glm::vec2(1, -1), glm::vec2(1, 1), glm::vec2(-1, 1)}) {
        MeshVertex vertex{};
        vertex.position = glm::vec3(xy, 0.f);
        vertex.normal = {0.f, 0.f, 1.f};
        quad.vertices.push_back(vertex);
        quad.localBounds.encapsulate(vertex.position);
    }
    quad.indices = {0, 1, 2, 0, 2, 3};
    const auto geometry = mesh_test::upload(assets, "weighted:quad", quad);
    require(geometry != nullptr, "weighted transparency quad could not upload");
    const auto addLayer = [&](const char* name, glm::vec3 center, glm::vec2 halfSize, glm::vec3 color, float alpha) {
        auto material = std::make_shared<MaterialAsset>();
        material->material.diffuseColor = glm::vec3(0.f);
        material->material.emissiveColor = color;
        material->material.opacity = alpha;
        auto mesh = std::make_unique<Mesh>();
        mesh->resource = geometry;
        mesh->localBounds = quad.localBounds;
        mesh->hasNormals = true;
        mesh->materialAsset = material;
        mesh->castShadows = false;
        auto node = std::make_unique<SceneNode>(name);
        node->getTransform().setLocalPosition(center);
        node->getTransform().setLocalScale(glm::vec3(halfSize, 1.f));
        node->addMesh(std::move(mesh));
        auto* result = node.get();
        require(scene.attach(std::move(node)), "weighted transparency layer could not attach");
        return std::pair{result, material};
    };
    const glm::vec3 background(.35f, .55f, .85f), red(3.f, .08f, .2f), blue(.07f, .3f, 4.f);
    const glm::vec3 foreground(0.f, 5.f, .1f);
    constexpr float redAlpha = .35f, blueAlpha = .65f, glassAlpha = .42f;
    const auto backdrop = addLayer("weighted:background", {0.f, 0.f, -1.f}, {4.f, 3.f}, background, 1.f);
    const glm::vec3 frontCenter(-.48f, 0.f, 1.5f);
    const auto foregroundLayer = addLayer("weighted:foreground", frontCenter, {.1f, .2f}, foreground, 1.f);
    const auto redLayer = addLayer("weighted:red", {0.f, 0.f, .2f}, {1.f, .7f}, red, redAlpha);
    const auto blueLayer = addLayer("weighted:blue", {0.f, 0.f, .75f}, {1.f, .7f}, blue, blueAlpha);

    RenderFrameOptions options;
    options.exportOpaqueColor = true;
    options.exportSceneDepth = true;
    options.exportSceneVelocity = true;
    options.captureSceneHistory = true;
    const auto capture = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == 0, "weighted fixture lost scene HDR");
        return frame;
    };
    const auto view = camera.getView(float(extent.x) / extent.y);
    const auto clip = view.viewProjection() * glm::vec4(frontCenter, 1.f);
    const glm::ivec2 blockedPixel((glm::vec2(clip) / clip.w * .5f + .5f) * glm::vec2(extent));
    const auto blockedOffset = blockedPixel.y * extent.x + blockedPixel.x;
    const auto centerOffset = (extent.y / 2) * extent.x + extent.x / 2;
    const auto close = [expectHalfScene](glm::vec3 a, glm::vec3 b) { return glm::length(a - b) < (expectHalfScene ? .003f : .0005f); };
    const auto readCenter = [&](const Texture2D* texture) {
        require(texture != nullptr, "weighted fixture lost a diagnostic attachment");
        return readPixels(*texture)[centerOffset];
    };

    const auto sorted = capture();
    const auto sortedColor = glm::vec3(readCenter(sorted.color));
    if (expectHalfScene) require(sorted.color->desc().format == TextureFormat::RGBA16_Float,
        "the scene target did not negotiate a blendable half-float attachment");
    require(sorted.weightedTransparencyDraws == 0 &&
        close(sortedColor, glm::mix(glm::mix(background, red, redAlpha), blue, blueAlpha)), "default transparent blend changed");
    redLayer.second->material.weightedTransparency = blueLayer.second->material.weightedTransparency = true;
    if (!context.supportsColorAttachmentBlend(TextureFormat::RGBA32_Float)) {
        const auto fallback = capture();
        require(fallback.weightedTransparencyDraws == 0 && close(glm::vec3(readCenter(fallback.color)), sortedColor),
            "unsupported weighted transparency did not retain the sorted scene");
        if (expectHalfScene) {
            options.bloom.enabled = true;
            const auto bloomFallback = capture();
            const auto bloomColor = glm::vec3(readCenter(bloomFallback.color));
            require(bloomFallback.hdrResourceName == "post.bloom" && bloomFallback.weightedTransparencyDraws == 0 &&
                bloomColor.b > sortedColor.b + .25f, "half-float ordered scene did not supply its emissive mask to Bloom");
            redLayer.second->material.weightedTransparency = blueLayer.second->material.weightedTransparency = false;
            const auto bloomReference = capture();
            require(close(glm::vec3(readCenter(bloomReference.color)), bloomColor), "half-float Bloom changed during ordered fallback");
            options.bloom.enabled = false;
            options.sceneSamples = 4;
            const auto msaaFallback = capture();
            require(msaaFallback.color->desc().format == TextureFormat::RGBA16_Float &&
                close(glm::vec3(readCenter(msaaFallback.color)), sortedColor), "MSAA resolve did not preserve the blendable HDR format");
            std::cout << backend << " missing RGBA32F blend used RGBA16F ordered HDR blue=" << sortedColor.b
                      << ", with emissive bloom=" << bloomColor.b << ", actual MSAA=" << msaaFallback.sceneSamples << '\n';
        }
        std::cout << backend << " weighted transparency unavailable, sorted fallback verified\n";
        return;
    }
    if (rejectAccumulation) {
        rejectAccumulation();
        const auto rejected = capture();
        require(rejected.weightedTransparencyDraws == 0 && close(glm::vec3(readCenter(rejected.color)), sortedColor),
            "failed weighted accumulation prevented sorted fallback");
    }
    if (failComposite) {
        failComposite();
        const auto fallback = capture();
        require(fallback.weightedTransparencyDraws == 0 && close(glm::vec3(readCenter(fallback.color)), sortedColor),
            "a failed weighted composite discarded the loaded scene instead of sorting transparency");
        std::cout << backend << " weighted composite failure retained sorted HDR\n";
    }
    const auto weighted = capture();
    const auto colors = readPixels(*weighted.color);
    const auto weightedColor = glm::vec3(colors[centerOffset]);
    // 两种覆盖率均大于 .1，累加后的权重为 alpha³。背景透过率为各层 1−alpha 的乘积。
    const float redWeight = redAlpha * redAlpha * redAlpha, blueWeight = blueAlpha * blueAlpha * blueAlpha;
    const float revealage = (1.f - redAlpha) * (1.f - blueAlpha);
    const auto mean = (red * redWeight + blue * blueWeight) / (redWeight + blueWeight);
    const auto expected = mean * (1.f - revealage) + background * revealage;
    require(weighted.weightedTransparencyDraws == 2 && close(weightedColor, expected) && !close(weightedColor, sortedColor),
        "weighted HDR did not match the alpha-weighted mean and analytic revealage");
    require(close(glm::vec3(colors[blockedOffset]), foreground) && close(glm::vec3(readCenter(weighted.opaqueColor)), background),
        "weighted fragments passed opaque depth or polluted the opaque color");

    redLayer.first->getTransform().setLocalPosition({0.f, 0.f, .75f});
    blueLayer.first->getTransform().setLocalPosition({0.f, 0.f, .2f});
    const auto reversed = capture();
    require(close(glm::vec3(readCenter(reversed.color)), weightedColor) && reversed.weightedTransparencyDraws == 2,
        "reversing the queue order changed weighted transparency");
    require(std::abs(readCenter(reversed.currentSceneHistory).a - 4.f) < .001f &&
        readCenter(reversed.sceneVelocityValidity).r > .99f && glm::length(glm::vec2(readCenter(reversed.sceneVelocity))) < .0001f,
        "moving weighted transparent layers changed opaque depth or rigid velocity");

    const auto glass = addLayer("weighted:sorted-glass", {0.f, 0.f, 1.05f}, {.7f, .6f}, glm::vec3(0.f), glassAlpha);
    glass.second->material.transmission = 1.f;
    glass.second->material.weightedTransparency = true;
    const auto withGlass = capture();
    const auto glassColor = glm::vec3(readCenter(withGlass.color));
    require(withGlass.weightedTransparencyDraws == 2 && withGlass.transparentTransmissionDraws == 1 &&
        close(glassColor, glm::mix(weightedColor, background, glassAlpha)),
        "glass entered the weighted pass or sampled weighted colors as opaque background");
    glass.first->setVisible(false);
    options.sceneSamples = 4;
    const auto msaa = capture();
    if (context.backend() == RenderBackend::OpenGL) {
        require(msaa.sceneSamples > 1 && msaa.sceneDepthResolved && msaa.weightedTransparencyDraws == 2 &&
            close(glm::vec3(readCenter(msaa.color)), weightedColor), "MSAA lost weighted transparency");
    } else if (msaa.sceneSamples > 1) require(msaa.weightedTransparencyDraws == 0 &&
        close(glm::vec3(readCenter(msaa.color)), glm::mix(glm::mix(background, blue, blueAlpha), red, redAlpha)),
        "actual MSAA did not fall back to the current sorted order");

    // 令两层具有相同覆盖范围。普通混合的等效单层可同时对照 HDR 与泛光遮罩。
    options.sceneSamples = 1;
    options.bloom.enabled = true;
    redLayer.first->getTransform().setLocalPosition({0.f, 0.f, .2f});
    const auto weightedBloom = capture();
    const auto weightedBloomImage = readPixels(*weightedBloom.color);
    require(weightedBloom.hdrResourceName == "post.bloom", "weighted fixture did not actually apply emissive bloom");
    blueLayer.first->setVisible(false);
    auto& equivalent = redLayer.second->material;
    equivalent.weightedTransparency = false;
    equivalent.opacity = 1.f - revealage;
    equivalent.emissiveColor = mean;
    const auto sortedBloom = capture();
    const auto sortedBloomImage = readPixels(*sortedBloom.color);
    require(sortedBloom.hdrResourceName == "post.bloom" &&
        std::equal(weightedBloomImage.begin(), weightedBloomImage.end(), sortedBloomImage.begin(), sortedBloomImage.end(),
            [](glm::vec4 a, glm::vec4 b) { return glm::length(a - b) < .001f; }),
        "weighted emissive bloom did not match the equivalent sorted reference");
    std::cout << backend << " weighted emissive bloom matched the equivalent sorted layer\n";

    backdrop.first->setVisible(false);
    foregroundLayer.first->setVisible(false);
    equivalent.opacity = .5f;
    equivalent.weightedTransparency = true;
    shader_test::IncludeSources source(backend);
    source.write("weighted-reload.vert", R"GLSL(#version 420 core
layout(location = 0) in vec3 position;
uniform mat4 projection;
uniform mat4 view;
uniform mat4 model;
void main() { gl_Position = projection * view * model * vec4(position, 1.0); }
)GLSL");
    source.write("weighted-reload.frag", R"GLSL(#version 420 core
#include "color.glsl"
layout(location = 0) out vec4 color;
layout(location = 1) out vec4 bloom;
void main() {
#ifdef ENGINE_WEIGHTED_TRANSPARENCY
    color = vec4(vec3(TEST_RED, 0.0, 0.0) * .125, .125);
    bloom = vec4(0.0, 0.0, 0.0, .69314718);
#else
    color = vec4(TEST_RED, 0.0, 0.0, .5);
    bloom = vec4(0.0, 0.0, 0.0, .5);
#endif
}
)GLSL");
    source.write("color.glsl", "#define TEST_RED 0.5\n");
    AssetManager reloadAssets(context, ".");
    auto& shaders = reloadAssets.getShaderLibrary();
    const ShaderHandle materialShader(ShaderLibrary::DefaultLitShaderName());
    ShaderPassDesc weightedPass{(source.root / "weighted-reload.vert").generic_string(),
        (source.root / "weighted-reload.frag").generic_string(), ""};
    weightedPass.supportsWeightedTransparency = true;
    shaders.registerPass(materialShader.name, ShaderPassType::Forward, weightedPass);
    Renderer hotRenderer(context, reloadAssets);
    hotRenderer.resize(extent.x, extent.y);
    const auto hotFrame = [&] {
        beginFrame();
        const auto frame = hotRenderer.renderFrame(scene, camera);
        endFrame();
        require(frame.color, "weighted reload fixture lost its scene");
        return frame;
    };
    const auto first = hotFrame();
    require(first.weightedTransparencyDraws == 1 && std::abs(readCenter(first.color).r - .25f) < .0005f,
        "same-name opt-in weighted technique was not initially active");
    const auto forward = shaders.getPassStrict(materialShader, ShaderPassType::Forward);
    const auto alternate = shaders.getWeightedTransparencyVariant(materialShader, false);
    require(forward && alternate, "weighted reload fixture did not retain both initial programs");
    const auto oldForward = forward->programRevision(), oldAlternate = alternate->programRevision();
    source.write("color.glsl", "#define TEST_RED 1.5\n#ifdef ENGINE_WEIGHTED_TRANSPARENCY\n#error Intentional weighted branch failure\n#endif\n");
    shaders.requestReload();
    const auto rejected = hotFrame();
    const auto rejectedRed = readCenter(rejected.color).r;
    std::cout << backend << " weighted hot-reload fallback red=" << rejectedRed
              << ", weighted draws=" << rejected.weightedTransparencyDraws << '\n';
    require(forward->programRevision() != oldForward && alternate->programRevision() == oldAlternate &&
        rejected.weightedTransparencyDraws == 0 && std::abs(rejectedRed - .75f) < .0005f,
        "weighted transparency used the retained alternate after the forward program changed");
    source.write("color.glsl", "#define TEST_RED 2.0\n");
    shaders.requestReload();
    const auto recovered = hotFrame();
    require(recovered.weightedTransparencyDraws == 1 && std::abs(readCenter(recovered.color).r - 1.f) < .0005f,
        "matching weighted programs did not recover after reload");
    std::cout << backend << " weighted revealage=" << revealage << ", OIT RGB=" << weightedColor.r << '/' << weightedColor.g
              << '/' << weightedColor.b << ", glass overlay RGB=" << glassColor.r << '/' << glassColor.g << '/' << glassColor.b
              << ", actual MSAA=" << msaa.sceneSamples << '\n';
}

} // 命名空间 surface_test 结束
