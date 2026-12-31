#pragma once

#include "hdr_test_source.h"
#include "mesh_upload_fixture.h"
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
    BeginFrame beginFrame, EndFrame endFrame, ReadPixels readPixels, const std::function<void()>& failUpsample = {},
    realtimerenderingengine::ScreenSpaceAoAlgorithm algorithm = realtimerenderingengine::ScreenSpaceAoAlgorithm::Ssao) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const glm::ivec2 extent(101, 69);
    Camera camera({0.f, 0.f, 3.f});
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
        auto surface = Mesh::fromAsset(assets.loadProceduralMesh(name, mesh));
        require(surface != nullptr, "SSAO fixture mesh was not uploaded");
        surface->castShadows = false;
        surface->receiveShadows = false;
        surface->publishSourceMaterial(material);
        auto node = std::make_unique<SceneNode>(name);
        node->addMesh(std::move(surface));
        require(target.attach(std::move(node)), "SSAO fixture surface could not attach");
        return material;
    };
    const std::array<glm::vec3, 4> wallCorners{{{-1.5f, -.9f, 0}, {1.5f, -.9f, 0}, {1.5f, .9f, 0}, {-1.5f, .9f, 0}}};
    const auto wall = addQuad(scene, "ssao:wall", wallCorners, {0, 0, 1});
    addQuad(scene, "ssao:corner", {{{-.45f, -.9f, 0}, {-.45f, .9f, 0}, {-.45f, .9f, .8f}, {-.45f, -.9f, .8f}}}, {1, 0, 0});
    addQuad(scene, "ssao:rod", {{{.508f, -.4f, 1.2f}, {.532f, -.4f, 1.2f}, {.532f, .4f, 1.2f}, {.508f, .4f, 1.2f}}}, {0, 0, 1});
    auto& direction = *scene.addDirectionalLight({0, 0, -1}, glm::vec3(1.f), 0.f).getLight();

    struct Readback {
        std::vector<glm::vec4> hdr;
        std::vector<glm::vec4> visibility;
        std::uint32_t sceneSamples;
    };
    RenderFrameOptions options;
    options.exportNormalRoughness = true;
    options.screenSpaceAo = {false, .65f, 2.5f, algorithm};
    const auto capture = [&](bool enable, float direct, bool inject = false) {
        options.screenSpaceAo.enabled = enable;
        direction.intensity = direct;
        beginFrame();
        if (inject) failUpsample();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == (inject ? 1u : 0u), "SSAO scene did not render");
        std::vector<glm::vec4> visibility;
        if (enable && !inject && options.screenSpaceAo.strength > 0.f) {
            require(frame.ambientOcclusion && frame.ambientOcclusionHalf && frame.sceneNormalRoughness &&
                frame.appliedScreenSpaceAo == options.screenSpaceAo.algorithm &&
                frame.ambientOcclusionHalf->width() == 51 && frame.ambientOcclusionHalf->height() == 35 &&
                frame.ambientOcclusion->width() == 101 && frame.ambientOcclusion->height() == 69,
                "SSAO did not publish the odd-sized half and full scene grids");
            visibility = readPixels(*frame.ambientOcclusion);
        } else require(!frame.ambientOcclusion && !frame.ambientOcclusionHalf && !frame.appliedScreenSpaceAo,
            "AO bypass retained an old output");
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
    const auto* mode = screenSpaceAoAlgorithmText(algorithm);
    std::cout << backend << ' ' << mode << " visibility plane=" << occluded.visibility[planeIndex].r << ", corner="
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
    if (algorithm == ScreenSpaceAoAlgorithm::Gtao) {
        // 在同一帧输入和同一接触像素对照 SSAO，检查地平线积分确实走独立路径。
        options.screenSpaceAo.algorithm = ScreenSpaceAoAlgorithm::Ssao;
        const auto ssao = capture(true, 0.f);
        options.screenSpaceAo.algorithm = ScreenSpaceAoAlgorithm::Gtao;
        const auto ssaoContact = ssao.visibility[contactIndex].r;
        std::cout << backend << " contact SSAO/GTAO visibility=" << ssaoContact << '/' << contactVisibility << '\n';
        require(std::abs(ssaoContact - contactVisibility) > .005f, "GTAO reused the SSAO contact estimate");
    }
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
    require((context.backend() == RenderBackend::OpenGL ? msaa.sceneSamples > 1 : msaa.sceneSamples == 1) &&
        !msaa.visibility.empty(), "MSAA preference suppressed AO");
    std::cout << backend << ' ' << mode << " contact HDR base / applied / material=" << ambient.hdr[contactIndex].r << '/'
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
    require(mappedFrame.sceneNormalRoughness && mappedFrame.ambientOcclusion && mappedFrame.ambientOcclusionHalf &&
        mappedFrame.appliedScreenSpaceAo == algorithm,
        "normal-mapped plane attachments were not published");
    const auto center = extent / 2;
    const auto packedNormal = readPixels(*mappedFrame.sceneNormalRoughness)[index(center)];
    require(std::abs(packedNormal.r - .75f) < .01f && std::abs(packedNormal.g - .5f) < .01f,
        "the normal map did not change the normal attachment");
    const auto minAround = [&](const Texture2D& image, glm::ivec2 sample, int radius) {
        const auto pixels = readPixels(image);
        float minimum = 1.f;
        for (int y = sample.y - radius; y <= sample.y + radius; ++y) {
            for (int x = sample.x - radius; x <= sample.x + radius; ++x) {
                minimum = (std::min)(minimum, pixels[y * image.width() + x].r);
            }
        }
        return minimum;
    };
    const auto minFull = minAround(*mappedFrame.ambientOcclusion, center, 2);
    const auto minHalf = minAround(*mappedFrame.ambientOcclusionHalf, center / 2, 2);
    std::cout << backend << ' ' << mode << " tilted plane half/full min=" << minHalf << '/' << minFull
              << ", normal oct RG=" << packedNormal.r << '/' << packedNormal.g << '\n';
    require(minHalf >= .996f && minFull >= .996f, "a coplanar normal-mapped wall self-occluded");

    if (algorithm == ScreenSpaceAoAlgorithm::Gtao) {
        Scene inclined("Isolated inclined plane");
        const float azimuth = glm::radians(22.5f);
        const glm::vec2 slope(std::cos(azimuth), std::sin(azimuth));
        auto inclinedCorners = wallCorners;
        for (auto& corner : inclinedCorners) corner.z = -glm::dot(glm::vec2(corner), slope);
        const auto inclinedNormal = glm::normalize(glm::vec3(slope, 1.f));
        addQuad(inclined, "gtao:inclined-plane", inclinedCorners, inclinedNormal);
        // 短半径使取整误差落在多个切片相位上，几何上仍只有这一个平面。
        options.screenSpaceAo.radius = .15f;
        beginFrame();
        const auto inclinedFrame = renderer.renderFrame(inclined, camera, options);
        endFrame();
        require(inclinedFrame.ambientOcclusion && inclinedFrame.ambientOcclusionHalf && inclinedFrame.sceneNormalRoughness &&
            inclinedFrame.appliedScreenSpaceAo == algorithm, "inclined GTAO plane attachments were not published");
        const auto inclinedPacked = readPixels(*inclinedFrame.sceneNormalRoughness)[index(center)];
        const auto expectedOct = .5f + .5f * slope / (1.f + slope.x + slope.y);
        require(glm::length(glm::vec2(inclinedPacked) - expectedOct) < .01f, "inclined GTAO fixture did not draw the intended plane");
        const auto inclinedHalf = minAround(*inclinedFrame.ambientOcclusionHalf, center / 2, 6);
        const auto inclinedFull = minAround(*inclinedFrame.ambientOcclusion, center, 12);
        std::cout << backend << " GTAO inclined plane half/full min=" << inclinedHalf << '/' << inclinedFull
                  << ", normal oct RG=" << inclinedPacked.r << '/' << inclinedPacked.g << '\n';
        require(inclinedHalf >= .996f && inclinedFull >= .996f, "a coplanar inclined wall self-occluded in GTAO");
        options.screenSpaceAo.radius = .65f;

        AssetManager fallbackAssets(context, ".");
        fallbackAssets.getShaderLibrary().registerPass(ShaderLibrary::GtaoShaderName(), ShaderPassType::Forward,
            {"resources/shaders/fullscreen.vert", (environment.root / "unavailable-gtao.frag").generic_string(), ""});
        Renderer fallbackRenderer(context, fallbackAssets);
        fallbackRenderer.resize(extent.x, extent.y);
        beginFrame();
        const auto fallback = fallbackRenderer.renderFrame(plane, camera, options);
        endFrame();
        require(fallback.color && fallback.ambientOcclusion && fallback.appliedScreenSpaceAo == ScreenSpaceAoAlgorithm::Ssao,
            "an unavailable GTAO program did not report the applied SSAO fallback");
        std::cout << backend << " unavailable GTAO used SSAO in the same scene frame\n";
    }

    // 天空自身无需 AO。编译器裁掉天空的采样器后，普通墙面仍应收到所选算法的结果。
    Scene outdoor("Outdoor AO receivers");
    auto skyCorners = wallCorners;
    for (auto& point : skyCorners) point.z = -2.f;
    addQuad(outdoor, "ssao:sky", skyCorners, {0, 0, 1})->shader.defines = {"MATERIAL_OUTDOOR_SKY", "MATERIAL_VIEW_ENVIRONMENT", "MATERIAL_NO_SURFACE_LIGHTING"};
    options.screenSpaceAo = {true, .65f, 2.5f, algorithm};
    beginFrame();
    const auto skyOnly = renderer.renderFrame(outdoor, camera, options);
    endFrame();
    require(skyOnly.color && !skyOnly.appliedScreenSpaceAo, "sky alone scheduled ambient occlusion");
    addQuad(outdoor, "ssao:receiver", wallCorners, {0, 0, 1});
    beginFrame();
    const auto mixed = renderer.renderFrame(outdoor, camera, options);
    endFrame();
    require(mixed.color && mixed.ambientOcclusion && mixed.appliedScreenSpaceAo == algorithm,
        "outdoor sky suppressed ambient occlusion on lit geometry");
    if (context.backend() == RenderBackend::OpenGL) {
        // 同一面墙上增加速度导出，不应再画一遍几何。相机右移，稳定网格上的墙面向左移动。
        require(mixed.sceneNormalRoughness, "standalone normal attachment missing");
        const auto visibility = readPixels(*mixed.ambientOcclusion)[index(center)].r;
        const auto passes = renderer.getLastRenderGraphStats().passCount;
        options.exportNormalRoughness = false;
        options.exportSceneVelocity = true;
        // 启用速度的第一帧记录物体姿态，下一帧才有可比较的前一帧世界矩阵。
        beginFrame();
        renderer.renderFrame(outdoor, camera, options);
        endFrame();
        camera.setPosition({.1f, 0.f, 3.f});
        beginFrame();
        const auto combined = renderer.renderFrame(outdoor, camera, options);
        endFrame();
        require(combined.sceneVelocity && combined.sceneVelocityValidity &&
            combined.ambientOcclusion && renderer.getLastRenderGraphStats().passCount == passes,
            "compatible velocity and normal outputs did not share one geometry pass");
        const auto velocity = readPixels(*combined.sceneVelocity)[index(center)];
        const float expectedX = -.5f * view.projection[0][0] * .1f / 3.f;
        require(readPixels(*combined.sceneVelocityValidity)[index(center)].r > .99f &&
            std::abs(velocity.x - expectedX) < .0001f && std::abs(velocity.y) < .0001f &&
            readPixels(*combined.ambientOcclusion)[index(center)].r == visibility,
            "combined surface pass changed the wall visibility or stable velocity");
        const Camera cut(camera.position());
        beginFrame();
        const auto reset = renderer.renderFrame(outdoor, cut, options);
        endFrame();
        require(reset.ambientOcclusion && reset.sceneVelocityValidity &&
            readPixels(*reset.sceneVelocityValidity)[index(center)].r == 0.f,
            "camera change carried motion across a cut or lost ambient occlusion");
    }
}

} // 命名空间 surface_test 结束
