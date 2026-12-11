#pragma once

#include "compute_buffer_fixture.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include <algorithm>
#include <iostream>
#include <string>

namespace surface_test {

template<class BeginFrame, class EndFrame, class ReadPixels>
void verifyScreenSpaceReflection(realtimerenderingengine::RenderContext& context, const char* backend, bool supportsTrace,
    BeginFrame beginFrame, EndFrame endFrame, ReadPixels readPixels) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const glm::ivec2 extent(121, 79);
    const Camera camera({0.f, 0.f, 3.f});
    const auto view = camera.getView(float(extent.x) / extent.y);
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(extent.x, extent.y);
    Scene scene("SSR ray intervals and opaque radiance");
    const auto addPanel = [&](const char* name, const glm::vec3& position, const glm::vec2& halfExtent,
        const glm::vec3& normal, const glm::vec3& emission, float opacity) {
        MeshAsset mesh;
        mesh.hasNormals = true;
        for (const auto& corner : {glm::vec2(-1, -1), glm::vec2(1, -1), glm::vec2(1, 1), glm::vec2(-1, 1)}) {
            MeshVertex vertex{};
            vertex.position = glm::vec3(corner * halfExtent, 0.f);
            vertex.normal = normal;
            mesh.vertices.push_back(vertex);
            mesh.localBounds.encapsulate(vertex.position);
        }
        mesh.indices = {0, 1, 2, 0, 2, 3};
        auto material = std::make_shared<MaterialAsset>();
        material->material.workflow = MaterialWorkflow::MetallicRoughness;
        material->material.diffuseColor = glm::vec3(0.f);
        material->material.emissiveColor = emission;
        material->material.opacity = opacity;
        material->material.roughness = .12f;
        material->material.alphaMode = opacity == 1.f ? MaterialAlphaMode::Opaque : MaterialAlphaMode::Blend;
        auto instance = std::make_unique<Mesh>();
        instance->resource = assets.loadMeshResource(name, mesh);
        instance->localBounds = mesh.localBounds;
        instance->hasNormals = true;
        instance->materialAsset = material;
        instance->castShadows = false;
        require(instance->resource != nullptr, "SSR fixture mesh could not upload");
        auto node = std::make_unique<SceneNode>(name);
        node->getTransform().setLocalPosition(position);
        node->addMesh(std::move(instance));
        auto* result = node.get();
        require(scene.attach(std::move(node)), "SSR fixture panel could not attach");
        return std::pair{result, material};
    };
    const glm::vec3 receiver(-.45f, 0.f, 0.f), emitter(.72f, 0.f, -.65f);
    const glm::vec3 towardEmitter = glm::normalize(emitter - receiver);
    // 令平面中心的反射射线穿过发光板中心。两者沿屏幕水平方向分开。
    const auto receiverNormal = glm::normalize(towardEmitter - glm::normalize(receiver - camera.position()));
    const auto mirror = addPanel("ssr:receiver", receiver, {.22f, .30f}, receiverNormal, {.035f, .015f, .015f}, 1.f);
    const auto lamp = addPanel("ssr:emitter", emitter, {.17f, .18f}, {0, 0, 1}, {.1f, .2f, 4.f}, 1.f);
    const auto transparent = addPanel("ssr:transparent", emitter + glm::vec3(5.f, 0.f, .03f), {.17f, .18f},
        {0, 0, 1}, {7.f, 0, 0}, .75f);
    const auto clip = view.viewProjection() * glm::vec4(receiver, 1.f);
    const glm::ivec2 center((glm::vec2(clip) / clip.w * .5f + .5f) * glm::vec2(extent));
    const auto offset = center.y * extent.x + center.x;

    RenderFrameOptions options;
    options.clearColor = {.025f, .025f, .025f, 1.f};
    options.screenSpaceReflection.maxDistance = 6.f;
    options.screenSpaceReflection.thickness = .09f;
    options.screenSpaceReflection.roughnessLimit = .9f;
    options.exportSceneDepth = true;
    const auto capture = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == 0, "SSR fixture did not publish scene HDR");
        return frame;
    };
    const auto baseline = capture();
    require(!baseline.screenSpaceReflectionTrace, "default rendering published unrequested SSR diagnostics");
    const auto baseColor = readPixels(*baseline.color);
    const auto verifyUnchangedHdr = [&](const RenderedFrame& frame) {
        const auto resultColors = readPixels(*frame.color);
        require(std::equal(baseColor.begin(), baseColor.end(), resultColors.begin(), resultColors.end(), [](const auto& a, const auto& b) {
            return glm::length(a - b) < .0001f;
        }), "trace diagnostics changed final scene lighting");
    };
    options.screenSpaceReflection.exportTrace = true;
    const auto polished = capture();
    if (!supportsTrace) {
        require(!polished.screenSpaceReflectionTrace && polished.sceneDepth, "unavailable SSR lost its base scene depth");
        verifyUnchangedHdr(polished);
        std::cout << backend << " SSR trace capability fallback preserved scene depth\n";
        return;
    }
    const auto readTrace = [&](const RenderedFrame& frame) {
        require(frame.screenSpaceReflectionTrace && frame.screenSpaceReflectionTrace->width() == extent.x &&
            frame.screenSpaceReflectionTrace->height() == extent.y, "SSR diagnostic grid did not match scene extent");
        return readPixels(*frame.screenSpaceReflectionTrace);
    };
    const auto trace = readTrace(polished);
    const auto hit = trace[offset];
    std::cout << backend << " SSR mirror center trace=" << hit.r << '/' << hit.g << '/' << hit.b << '/' << hit.a << '\n';
    require(hit.b > 2.f && hit.a > .5f, "SSR did not return the visible blue emitter on the mirror");
    verifyUnchangedHdr(polished);

    mirror.second->material.roughness = .65f;
    const auto rough = readTrace(capture())[offset];
    require(rough.a > .3f && rough.b > .05f && rough.b < hit.b * .8f, "roughness did not choose filtered opaque HDR");
    mirror.second->material.roughness = .12f;
    transparent.first->getTransform().setLocalPosition(emitter + glm::vec3(0.f, 0.f, .03f));
    const auto overlayFrame = capture();
    const auto overlayTrace = readTrace(overlayFrame);
    require(glm::length(overlayTrace[offset] - hit) < .0001f, "transparent color or depth entered the SSR trace");

    transparent.first->getTransform().setLocalPosition(emitter + glm::vec3(5.f, 0.f, .03f));
    lamp.first->getTransform().setLocalPosition(emitter + glm::vec3(5.f, 0.f, 0.f));
    const auto miss = readTrace(capture())[offset];
    require(miss == glm::vec4(0.f), "an offscreen emitter produced an SSR hit");

    mirror.first->getTransform().setLocalPosition(receiver + glm::vec3(5.f, 0.f, 0.f));
    const auto worldAtPixel = [&](glm::vec2 pixel, float depth) {
        const glm::vec2 ndc = pixel * 2.f / glm::vec2(extent) - 1.f;
        return camera.position() + glm::vec3(ndc.x * depth / view.projection[0][0],
            ndc.y * depth / view.projection[1][1], -depth);
    };
    const auto halfSizeAtDepth = [&](glm::vec2 pixels, float depth) {
        return 2.f * pixels * depth / (glm::vec2(extent) * glm::vec2(view.projection[0][0], view.projection[1][1]));
    };
    const glm::ivec2 longRayOrigin(34, 39);
    const auto longReceiver = worldAtPixel(glm::vec2(longRayOrigin) + .5f, 3.f);
    const auto longEmitter = worldAtPixel({89.5f, 39.5f}, 3.65f);
    const auto longNormal = glm::normalize(glm::normalize(longEmitter - longReceiver) -
        glm::normalize(longReceiver - camera.position()));
    addPanel("ssr:long-receiver", longReceiver, halfSizeAtDepth({4.f, 3.f}, 3.f), longNormal, glm::vec3(0.f), 1.f);
    addPanel("ssr:thin-emitter", longEmitter, halfSizeAtDepth({2.5f, .45f}, 3.65f), {0, 0, 1}, {.1f, .2f, 4.f}, 1.f);
    // 射线所在行留空。相邻行交替覆以 2 和 7 的视深，使父格深度范围包含射线。
    for (int x = 40; x < 87; ++x) {
        const float depth = x % 2 == 0 ? 2.f : 7.f;
        const auto name = "ssr:adjacent-depth-" + std::to_string(x);
        addPanel(name.c_str(), worldAtPixel({float(x) + .5f, 38.5f}, depth), halfSizeAtDepth({.45f, .45f}, depth),
            {0, 0, 1}, glm::vec3(0.f), 1.f);
    }
    const auto denseHit = readTrace(capture())[longRayOrigin.y * extent.x + longRayOrigin.x];
    std::cout << backend << " SSR neighboring depths 2/7, 55-pixel thin-emitter ray blue=" << denseHit.b
              << ", confidence=" << denseHit.a << '\n';
    require(denseHit.b > 1.f && denseHit.a > .5f, "SSR did not reach a thin emitter behind coarse cells overlapping the ray");

    options.sceneSamples = 4;
    const auto multisampled = capture();
    if (multisampled.sceneSamples > 1) require(!multisampled.screenSpaceReflectionTrace,
        "multisampled frame unexpectedly traced without scene depth");
    std::cout << backend << " SSR sharp / rough blue=" << hit.b << '/' << rough.b << ", rough confidence=" << rough.a
              << ", offscreen confidence=" << miss.a << ", MSAA=" << multisampled.sceneSamples << '\n';
}

} // 命名空间 surface_test 结束
