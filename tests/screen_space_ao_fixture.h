#pragma once

#include "hdr_test_source.h"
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
void verifyScreenSpaceAo(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, EndFrame endFrame, ReadPixels readPixels, const std::function<void()>& failUpsample = {}) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const glm::ivec2 extent(101, 69);
    const Camera camera({0.f, 0.f, 3.f});
    const auto view = camera.getView(float(extent.x) / extent.y);
    AssetManager assets(context, ".");
    Scene scene("Screen-space ambient occlusion");
    Renderer renderer(context, assets);
    renderer.resize(extent.x, extent.y);
    const auto addQuad = [&](Scene& target, const char* name, const std::array<glm::vec3, 4>& corners, glm::vec3 normal) {
        MeshAsset mesh;
        mesh.hasNormals = mesh.hasTexCoords = mesh.hasTangents = true;
        const std::array<glm::vec2, 4> coordinates{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
        const auto tangent = glm::normalize(corners[1] - corners[0]);
        for (std::size_t index = 0; index < corners.size(); ++index) {
            MeshVertex vertex{};
            vertex.position = corners[index];
            vertex.normal = normal;
            vertex.texCoords = coordinates[index];
            vertex.tangent = tangent;
            vertex.bitangent = glm::cross(normal, tangent);
            mesh.vertices.push_back(vertex);
            mesh.localBounds.encapsulate(vertex.position);
        }
        mesh.indices = {0, 1, 2, 0, 2, 3};
        auto material = std::make_shared<MaterialAsset>();
        material->material.workflow = MaterialWorkflow::MetallicRoughness;
        material->material.diffuseColor = glm::vec3(.6f);
        material->material.ambientColor = glm::vec3(.5f);
        material->material.emissiveColor = glm::vec3(.025f);
        auto surface = std::make_unique<Mesh>();
        surface->resource = assets.loadMeshResource(name, mesh);
        surface->localBounds = mesh.localBounds;
        surface->hasNormals = surface->hasTexCoords = surface->hasTangents = true;
        surface->castShadows = false;
        surface->receiveShadows = false;
        surface->materialAsset = material;
        require(surface->resource != nullptr, "SSAO fixture mesh was not uploaded");
        auto node = std::make_unique<SceneNode>(name);
        node->addMesh(std::move(surface));
        require(target.attach(std::move(node)), "SSAO fixture surface could not attach");
        return material;
    };
    const std::array<glm::vec3, 4> wallCorners{{{-1.5f, -.9f, 0}, {1.5f, -.9f, 0}, {1.5f, .9f, 0}, {-1.5f, .9f, 0}}};
    const auto wall = addQuad(scene, "ssao:wall", wallCorners, {0, 0, 1});
    addQuad(scene, "ssao:corner", {{{-.45f, -.9f, 0}, {-.45f, .9f, 0}, {-.45f, .9f, .8f}, {-.45f, -.9f, .8f}}}, {1, 0, 0});
    addQuad(scene, "ssao:rod", {{{.508f, -.4f, 1.2f}, {.532f, -.4f, 1.2f}, {.532f, .4f, 1.2f}, {.508f, .4f, 1.2f}}}, {0, 0, 1});
    auto* direction = static_cast<DirectionLight*>(scene.AddLight(LightType::Direction, {0, 0, -1}, glm::vec3(1.f), 0.f));

    struct Readback {
        std::vector<glm::vec4> hdr;
        std::vector<glm::vec4> visibility;
        std::uint32_t sceneSamples;
    };
    RenderFrameOptions options;
    options.exportNormalRoughness = true;
    options.screenSpaceAo = {false, .65f, 2.5f};
    const auto capture = [&](bool enable, float direct, bool inject = false) {
        options.screenSpaceAo.enabled = enable;
        direction->setIntensity(direct);
        beginFrame();
        if (inject) failUpsample();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == (inject ? 1u : 0u), "SSAO scene did not render");
        std::vector<glm::vec4> visibility;
        if (enable && !inject && frame.sceneSamples == 1 && options.screenSpaceAo.strength > 0.f) {
            require(frame.ambientOcclusion && frame.ambientOcclusionHalf && frame.sceneNormalRoughness &&
                frame.ambientOcclusionHalf->width() == 51 && frame.ambientOcclusionHalf->height() == 35 &&
                frame.ambientOcclusion->width() == 101 && frame.ambientOcclusion->height() == 69,
                "SSAO did not publish the odd-sized half and full scene grids");
            visibility = readPixels(*frame.ambientOcclusion);
        } else require(!frame.ambientOcclusion && !frame.ambientOcclusionHalf, "SSAO bypass retained an old output");
        return Readback{readPixels(*frame.color), std::move(visibility), frame.sceneSamples};
    };
    const auto project = [&](glm::vec3 world) {
        const auto clip = view.viewProjection() * glm::vec4(world, 1.f);
        return glm::ivec2((glm::vec2(clip) / clip.w * .5f + .5f) * glm::vec2(extent));
    };
    const auto index = [&](glm::ivec2 pixel) { return pixel.y * extent.x + pixel.x; };
    const auto ambient = capture(false, 0.f);
    const auto occluded = capture(true, 0.f);
    if (failUpsample) {
        const auto fallback = capture(true, 0.f, true);
        require(std::equal(ambient.hdr.begin(), ambient.hdr.end(), fallback.hdr.begin(), [](const auto& base, const auto& failed) {
            return glm::length(base - failed) < .0005f;
        }), "SSAO upsample failure did not preserve original ambient lighting");
    }
    const auto seam = project({-.45f, 0, 0});
    glm::ivec2 contact = seam + glm::ivec2(1, 0);
    for (int x = 1; x <= 5; ++x) {
        const auto pixel = seam + glm::ivec2(x, 0);
        if (occluded.visibility[index(pixel)].r < occluded.visibility[index(contact)].r) contact = pixel;
    }
    const auto contactIndex = index(contact);
    const auto planeIndex = index(project({.38f, 0, 0}));
    const auto rod = project({.52f, 0, 1.2f});
    std::cout << backend << " SSAO visibility plane=" << occluded.visibility[planeIndex].r << ", corner="
              << occluded.visibility[contactIndex].r << ", rod region=";
    for (int x = -3; x <= 3; ++x) std::cout << ' ' << occluded.visibility[index(rod + glm::ivec2(x, 0))].r;
    std::cout << '\n';
    require(occluded.visibility[planeIndex].r >= .996f && occluded.visibility[contactIndex].r < .95f &&
        occluded.visibility.front().r == 1.f, "SSAO did not leave the plane neutral or darken the corner");
    for (int x = -3; x <= 3; ++x) {
        // 细杆与背墙的深度间距超过采样半径，双边重建不得在边缘产生黑晕。
        require(occluded.visibility[index(rod + glm::ivec2(x, 0))].r >= .996f, "SSAO leaked across the thin rod depth edge");
    }
    const float contactVisibility = occluded.visibility[contactIndex].r;
    const float expectedAmbient = .6f * .5f * contactVisibility + .025f;
    require(std::abs(occluded.hdr[contactIndex].r - expectedAmbient) < .0005f &&
        std::abs(ambient.hdr[contactIndex].r - .325f) < .0005f, "SSAO was not applied only to the environment diffuse term");

    const auto directOff = capture(false, 2.f);
    const auto directOn = capture(true, 2.f);
    const auto unoccludedDirect = directOff.hdr[contactIndex] - ambient.hdr[contactIndex];
    require(unoccludedDirect.r > .25f &&
        glm::length(directOn.hdr[contactIndex] - occluded.hdr[contactIndex] - unoccludedDirect) < .0005f,
        "SSAO changed direct directional lighting");

    const glm::vec4 black(0.f);
    TextureDesc texture;
    texture.width = texture.height = 1;
    texture.format = TextureFormat::RGBA32_Float;
    const TextureUpload2D upload{&black, sizeof(black)};
    wall->material.setAoMap(context.createTexture2D(texture, &upload));
    require(wall->material.hasAoMap(), "SSAO material AO texture could not be uploaded");
    wall->material.occlusionStrength = .4f;
    const auto withMaterialAo = capture(true, 0.f);
    require(std::abs(withMaterialAo.hdr[contactIndex].r - (.3f * .6f * contactVisibility + .025f)) < .0005f,
        "screen-space and material AO did not combine on environment diffuse");

    shader_test::IncludeSources environment(backend);
    shader_test::writeRadianceHdr(environment, "flat.hdr", 32, 16, [](int, int) { return glm::vec3(.75f); });
    scene.setEnvironmentHdrPath((environment.root / "flat.hdr").generic_string());
    wall->material.occlusionStrength = 0.f;
    wall->material.metallic = 1.f;
    const auto probeOff = capture(false, 0.f);
    const auto probeOn = capture(true, 0.f);
    require(probeOff.hdr[contactIndex].r > .1f &&
        glm::length(probeOff.hdr[contactIndex] - probeOn.hdr[contactIndex]) < .0005f,
        "SSAO attenuated environment specular on a metallic surface");

    options.screenSpaceAo.strength = 0.f;
    const auto bypass = capture(true, 0.f);
    require(glm::length(bypass.hdr[contactIndex] - probeOff.hdr[contactIndex]) < .0005f,
        "zero SSAO strength did not bypass the effect");
    options.screenSpaceAo.strength = 2.5f;
    options.sceneSamples = 4;
    const auto msaa = capture(true, 0.f);
    std::cout << backend << " SSAO contact HDR base / applied / material=" << ambient.hdr[contactIndex].r << '/'
              << occluded.hdr[contactIndex].r << '/' << withMaterialAo.hdr[contactIndex].r << ", direct=" << unoccludedDirect.r
              << ", probe specular=" << probeOn.hdr[contactIndex].r << ", MSAA=" << msaa.sceneSamples << '\n';

    Scene plane("Normal-mapped isolated plane");
    const auto mapped = addQuad(plane, "ssao:mapped-plane", wallCorners, {0, 0, 1});
    // 将切线法线朝 +X 偏转 45°。深度仍来自未变形的平墙。
    const glm::vec4 tiltedNormal(.8535534f, .5f, .8535534f, 1.f);
    const TextureUpload2D normalUpload{&tiltedNormal, sizeof(tiltedNormal)};
    mapped->material.setNormalMap(context.createTexture2D(texture, &normalUpload));
    require(mapped->material.hasNormalMap(), "SSAO normal map could not be uploaded");
    options.sceneSamples = 1;
    beginFrame();
    const auto mappedFrame = renderer.renderFrame(plane, camera, options);
    endFrame();
    require(mappedFrame.sceneNormalRoughness && mappedFrame.ambientOcclusion && mappedFrame.ambientOcclusionHalf,
        "normal-mapped plane attachments were not published");
    const auto center = extent / 2;
    const auto packedNormal = readPixels(*mappedFrame.sceneNormalRoughness)[index(center)];
    require(std::abs(packedNormal.r - .75f) < .01f && std::abs(packedNormal.g - .5f) < .01f,
        "the normal map did not change the normal attachment");
    const auto mappedVisibility = readPixels(*mappedFrame.ambientOcclusion);
    const auto mappedHalf = readPixels(*mappedFrame.ambientOcclusionHalf);
    const auto halfWidth = mappedFrame.ambientOcclusionHalf->width();
    float minFull = 1.f, minHalf = 1.f;
    for (int y = -2; y <= 2; ++y) {
        for (int x = -2; x <= 2; ++x) {
            minFull = (std::min)(minFull, mappedVisibility[index(center + glm::ivec2(x, y))].r);
            minHalf = (std::min)(minHalf, mappedHalf[(center.y / 2 + y) * halfWidth + center.x / 2 + x].r);
        }
    }
    std::cout << backend << " SSAO tilted plane half/full min=" << minHalf << '/' << minFull
              << ", normal oct RG=" << packedNormal.r << '/' << packedNormal.g << '\n';
    require(minHalf >= .996f && minFull >= .996f, "a coplanar normal-mapped wall self-occluded");
}

} // 命名空间 surface_test 结束
