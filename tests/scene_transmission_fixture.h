#pragma once

#include "compute_buffer_fixture.h"
#include "mesh_upload_fixture.h"
#include "shader_include_fixture.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Base/Light.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/RHI/Shader.h>
#include <Engine/Scene/Scene.h>
#include <functional>
#include <iostream>

namespace surface_test {

template<class BeginFrame, class EndFrame, class ReadPixels>
void verifySceneTransmission(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, EndFrame endFrame, ReadPixels readPixels, const std::function<void()>& rejectBackground = {}) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const glm::ivec2 extent(101, 73);
    const Camera camera({0.f, 0.f, 3.f});
    const auto view = camera.getView(float(extent.x) / extent.y);
    Scene scene("Refraction and sorted intersecting glass");
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(extent.x, extent.y);

    const auto addPanel = [&](const char* name, glm::vec3 center, glm::vec2 halfSize, glm::vec3 normal, glm::vec3 emissive) {
        MeshAsset quad;
        quad.hasNormals = true;
        for (const auto corner : {glm::vec2(-1, -1), glm::vec2(1, -1), glm::vec2(1, 1), glm::vec2(-1, 1)}) {
            MeshVertex vertex{};
            vertex.position = glm::vec3(corner * halfSize, 0.f);
            vertex.normal = normal;
            quad.vertices.push_back(vertex);
            quad.localBounds.encapsulate(vertex.position);
        }
        quad.indices = {0, 1, 2, 0, 2, 3};
        auto material = std::make_shared<MaterialAsset>();
        material->material.workflow = MaterialWorkflow::MetallicRoughness;
        material->material.diffuseColor = glm::vec3(0.f);
        material->material.emissiveColor = emissive;
        auto mesh = std::make_unique<Mesh>();
        mesh->resource = mesh_test::upload(assets, name, quad);
        mesh->localBounds = quad.localBounds;
        mesh->hasNormals = true;
        mesh->materialAsset = material;
        mesh->castShadows = false;
        require(mesh->resource != nullptr, "transmission fixture mesh could not upload");
        auto node = std::make_unique<SceneNode>(name);
        node->getTransform().setLocalPosition(center);
        node->addMesh(std::move(mesh));
        auto* result = node.get();
        require(scene.attach(std::move(node)), "transmission fixture panel could not attach");
        return std::pair{result, material};
    };
    const glm::vec3 leftColor(2.f, 1.f, .5f), rightColor(.25f, .5f, 3.f);
    const glm::vec3 forward(0.f, 0.f, 1.f), glassNormal = glm::normalize(glm::vec3(.8f, 0.f, .6f));
    // 背板位于最厚玻璃的出射点之后，前景遮挡另行布置。
    const auto left = addPanel("transmission:left", {-1.5f, 0.f, -2.f}, {1.5f, 2.f}, forward, leftColor);
    const auto right = addPanel("transmission:right", {1.5f, 0.f, -2.f}, {1.5f, 2.f}, forward, rightColor);
    const auto glass = addPanel("transmission:near", glm::vec3(0.f), {1.0f, .65f}, glassNormal, glm::vec3(0.f));
    auto& material = glass.second->material;
    material.transmission = 1.f;
    material.transmissionThickness = 1.f;
    const glm::ivec2 pixel(extent.x / 2 + 4, extent.y / 2);
    const auto offset = pixel.y * extent.x + pixel.x;

    RenderFrameOptions options;
    options.exportOpaqueColor = true;
    options.exportSceneDepth = true;
    options.exportSceneVelocity = true;
    options.captureSceneHistory = true;
    const auto capture = [&](const Texture2D* hostTexture = nullptr) {
        beginFrame();
        if (hostTexture) context.bindTexture2D(0, hostTexture);
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == 0, "transmission fixture lost scene HDR");
        return frame;
    };
    const auto read = [&](const Texture2D* texture) {
        require(texture != nullptr, "transmission fixture did not publish its requested attachment");
        return readPixels(*texture)[offset];
    };
    const auto close = [](glm::vec3 actual, glm::vec3 expected) { return glm::length(actual - expected) < .002f; };

    const auto through = capture();
    const auto identityColor = glm::vec3(read(through.color));
    require(through.transparentTransmissionDraws == 1 && close(identityColor, rightColor),
        "unit IOR changed the refracted coordinate or failed to classify Auto glass");
    require(close(glm::vec3(read(through.opaqueColor)), rightColor) &&
        std::abs(read(through.currentSceneHistory).a - 5.f) < .001f, "glass overwrote the opaque snapshot or history depth");

    material.transmissionAbsorption = {.5f, 1.f, 0.f};
    const auto pixelNdc = (glm::vec2(pixel) + .5f) / glm::vec2(extent) * 2.f - 1.f;
    const auto ray = glm::normalize(glm::vec3(pixelNdc.x / view.projection[0][0], pixelNdc.y / view.projection[1][1], -1.f));
    const float path = 1.f / -glm::dot(ray, glassNormal);
    const auto expectedAbsorption = rightColor * glm::exp(-material.transmissionAbsorption * path);
    const auto absorbed = glm::vec3(read(capture().color));
    require(close(absorbed, expectedAbsorption), "Beer-Lambert attenuation did not use the refracted path length");
    material.transmissionThickness = .5f;
    require(close(glm::vec3(read(capture().color)), rightColor * glm::exp(-material.transmissionAbsorption * (.5f * path))),
        "halving thickness did not halve optical depth");
    material.transmissionThickness = 1.f;
    material.transmissionAbsorption = glm::vec3(0.f);
    material.refractiveIndex = 1.5f;
    const auto refracted = glm::vec3(read(capture().color));
    require(refracted.r > 1.4f && refracted.b < 1.f, "IOR and finite thickness did not shift to the other side of the HDR edge");

    const auto rayEntrance = -3.f / ray.z * ray;
    const auto inside = glm::refract(ray, glassNormal, 1.f / material.refractiveIndex);
    const auto exitView = rayEntrance + inside / -glm::dot(inside, glassNormal);
    const auto exitClip = view.projection * glm::vec4(exitView, 1.f);
    const glm::vec2 exitNdc = glm::vec2(exitClip) / exitClip.w;
    constexpr float guardDepth = 2.6f;
    const glm::vec3 guardCenter(exitNdc.x * guardDepth / view.projection[0][0], 0.f, 3.f - guardDepth);
    const glm::vec2 guardHalfSize = 5.f * guardDepth / (glm::vec2(extent) * glm::vec2(view.projection[0][0], view.projection[1][1]));
    const auto guard = addPanel("transmission:foreground", guardCenter, guardHalfSize, forward, {0.f, 9.f, 0.f});
    const auto foregroundRejected = glm::vec3(read(capture().color));
    require(foregroundRejected.g < 1.f && foregroundRejected.b > 2.5f,
        "refraction sampled a foreground surface before the glass exit");
    guard.first->setVisible(false);

    material.refractiveIndex = 1.f;
    // 面板位于入口和出射点之间，并覆盖原像素及该像素的双线性邻域。
    const auto innerPosition = camera.position() - ray * (3.4f / ray.z);
    const auto inner = addPanel("transmission:interior", innerPosition, {.3f, .3f}, forward, {0.f, 9.f, 0.f});
    const auto interiorColor = glm::vec3(read(capture().color));
    std::cout << backend << " transmission rejected interior green=" << interiorColor.g << '\n';
    inner.first->setVisible(false);

    material.transmissionAbsorption = {.55f, 0.f, .85f};
    glass.first->getTransform().setLocalRotation({0.f, 20.f, 0.f});
    const auto farGlass = addPanel("transmission:far", {0.f, 0.f, -.32f}, {1.0f, .65f}, forward, glm::vec3(0.f));
    auto& farMaterial = farGlass.second->material;
    farMaterial.transmission = 1.f;
    farMaterial.transmissionThickness = .4f;
    farMaterial.transmissionAbsorption = {0.f, .65f, .2f};
    farGlass.first->getTransform().setLocalRotation({0.f, -20.f, 0.f});
    farGlass.first->setVisible(false);
    const auto nearTerm = glm::vec3(read(capture().color));
    farGlass.first->setVisible(true);
    glass.first->setVisible(false);
    const auto farTerm = glm::vec3(read(capture().color));
    glass.first->setVisible(true);
    material.opacity = .4f;
    farMaterial.opacity = .65f;
    const auto stacked = capture();
    const auto expectedStack = glm::mix(glm::mix(rightColor, farTerm, farMaterial.opacity), nearTerm, material.opacity);
    require(stacked.transparentTransmissionDraws == 2 && close(glm::vec3(read(stacked.color)), expectedStack),
        "intersecting glass did not preserve far-to-near mixing over the same opaque input");
    glass.first->getTransform().setLocalPosition({.03f, 0.f, 0.f});
    const auto moved = capture();
    require(std::abs(read(moved.currentSceneHistory).a - 5.f) < .001f && read(moved.sceneVelocityValidity).r > .99f &&
        glm::length(glm::vec2(read(moved.sceneVelocity))) < .0001f, "glass motion changed opaque depth or rigid velocity");
    glass.first->getTransform().setLocalPosition(glm::vec3(0.f));

    if (rejectBackground) {
        material.transmission = farMaterial.transmission = 0.f;
        const auto baseline = readPixels(*capture().color);
        material.transmission = farMaterial.transmission = 1.f;
        rejectBackground();
        const auto fallback = capture();
        require(fallback.transparentTransmissionDraws == 0 && readPixels(*fallback.color) == baseline,
            "unavailable background did not preserve ordinary sorted transparency");
    }

    shader_test::IncludeSources shaderFiles(backend);
    shaderFiles.write("transmission-host.vert", R"GLSL(#version 420 core
layout(location = 0) in vec3 position;
uniform mat4 projection;
uniform mat4 view;
uniform mat4 model;
void main() {
    gl_Position = projection * view * model * vec4(position, 1.0);
}
)GLSL");
    shaderFiles.write("transmission-host.frag", R"GLSL(#version 420 core
layout(location = 0) out vec4 sceneColor;
layout(location = 1) out vec4 bloomColor;
uniform sampler2D hostColor;
uniform float opacity;
void main() {
    sceneColor = vec4(texelFetch(hostColor, ivec2(0), 0).rgb, opacity);
    bloomColor = vec4(0.0, 0.0, 0.0, opacity);
}
)GLSL");
    const ShaderHandle hostShader("tests/transmission/host-slot");
    assets.getShaderLibrary().registerPass(hostShader.name, ShaderPassType::Forward,
        {(shaderFiles.root / "transmission-host.vert").generic_string(), (shaderFiles.root / "transmission-host.frag").generic_string(), ""});
    const auto shader = assets.getShaderLibrary().getPassStrict(hostShader, ShaderPassType::Forward);
    require(shader != nullptr, "transmission host shader did not compile");
    shader->use();
    shader->setInt("hostColor", 0);
    const auto custom = addPanel("transmission:host", {0.f, 0.f, -.14f}, {.85f, .6f}, forward, glm::vec3(0.f));
    custom.second->shader = hostShader;
    custom.second->material.opacity = .35f;
    const glm::vec4 hostColor(.375f, .75f, 1.5f, 1.f);
    TextureDesc hostDesc;
    hostDesc.width = hostDesc.height = 1;
    hostDesc.format = TextureFormat::RGBA32_Float;
    const TextureUpload2D upload{&hostColor, sizeof(hostColor)};
    const auto hostTexture = context.createTexture2D(hostDesc, &upload);
    require(hostTexture != nullptr, "transmission host texture did not upload");
    const auto mixed = capture(hostTexture.get());
    // 宿主自定义绘制夹在两次透射绘制之间，依次做三个 over 混合。
    const auto afterFar = glm::mix(rightColor, farTerm, farMaterial.opacity);
    const auto afterHost = glm::mix(afterFar, glm::vec3(hostColor), custom.second->material.opacity);
    const auto expectedMixed = glm::mix(afterHost, nearTerm, material.opacity);
    const auto mixedColor = glm::vec3(read(mixed.color));
    require(mixed.transparentTransmissionDraws == 2 && close(mixedColor, expectedMixed),
        "a refractive draw overwrote the host sampler for the next sorted item");
    std::cout << backend << " transmission sorted glass and host RGB=" << mixedColor.r << '/' << mixedColor.g << '/' << mixedColor.b
              << ", retained opaque view depth=5 and zero rigid velocity\n";
    custom.first->setVisible(false);

    options.sceneSamples = 4;
    const auto msaa = capture();
    if (context.backend() == RenderBackend::OpenGL) {
        require(msaa.sceneSamples > 1 && msaa.sceneDepthResolved && msaa.transparentTransmissionDraws == 2 &&
            msaa.opaqueColor, "MSAA lost the glass transmission inputs");
    } else if (msaa.sceneSamples > 1) require(msaa.transparentTransmissionDraws == 0 && !msaa.opaqueColor,
        "multisample transparency tried to sample unresolved opaque data");
    options.sceneSamples = 1;
    farGlass.first->setVisible(false);
    left.second->material.emissiveColor = right.second->material.emissiveColor = glm::vec3(0.f);
    glass.first->getTransform().setLocalRotation(glm::vec3(0.f));
    material.alphaMode = MaterialAlphaMode::Blend;
    material.opacity = 1.f;
    material.roughness = .29f;
    material.refractiveIndex = 1.5f;
    material.transmission = 0.f;
    material.transmissionAbsorption = glm::vec3(0.f);
    scene.addDirectionalLight(-glm::reflect(ray, glassNormal), glm::vec3(1.f), 2.f);
    const auto mirror = glm::vec3(read(capture().color));
    material.transmission = 1.f;
    const auto transmittingMirror = glm::vec3(read(capture().color));
    std::cout << backend << " transmission black-background direct mirror blue=" << mirror.b << '/' << transmittingMirror.b << '\n';
    require(mirror.b > .3f && close(mirror, transmittingMirror), "glass transmission attenuated the existing direct mirror contribution");
    require(close(interiorColor, glm::vec3(0.f)), "transmission fallback returned radiance from inside the glass");
    std::cout << backend << " transmission unit IOR blue=" << identityColor.b << ", IOR 1.5 R/B=" << refracted.r << '/' << refracted.b
              << ", foreground rejected blue=" << foregroundRejected.b << ", absorption RGB=" << absorbed.r << '/' << absorbed.g
              << '/' << absorbed.b << ", 4x path=" << msaa.sceneSamples << '\n';
}

} // 命名空间 surface_test 结束
