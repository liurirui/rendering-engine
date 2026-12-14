#pragma once

#include "analytic_fog_fixture.h"
#include "fog_evidence.h"
#include "shader_include_fixture.h"
#include <Engine/RHI/Shader.h>
#include <iterator>

namespace volume_test {

template<class BeginFrame, class SubmitFrame, class ReadPixels>
void verifyTransparentFog(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, SubmitFrame submitFrame, ReadPixels readPixels, bool volumeAvailable,
    const std::function<void()>& rejectFogMedium = {}) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const glm::ivec2 extent{53, 35};
    const std::array probes{glm::ivec2{26, 17}, glm::ivec2{11, 24}};
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(extent.x, extent.y);
    Scene scene("Fogged transparent fragments at three depths");
    Camera camera({0.f, 0.f, 3.f});

    MeshAsset panel;
    panel.hasNormals = true;
    for (const auto corner : {glm::vec2(-2.8f, -2.f), glm::vec2(2.8f, -2.f), glm::vec2(2.8f, 2.f), glm::vec2(-2.8f, 2.f)}) {
        MeshVertex vertex{};
        vertex.position = glm::vec3(corner, 0.f);
        vertex.normal = {0.f, 0.f, 1.f};
        panel.vertices.push_back(vertex);
        panel.localBounds.encapsulate(vertex.position);
    }
    panel.indices = {0, 1, 2, 0, 2, 3};
    const auto geometry = assets.loadMeshResource("fog:transparent-panel", panel);
    require(geometry != nullptr, "fogged transparency panel did not upload");
    const auto addLayer = [&](const char* name, float depth, glm::vec3 color, float opacity, SceneNode** created = nullptr) {
        const auto material = std::make_shared<MaterialAsset>();
        material->material.diffuseColor = glm::vec3(0.f);
        material->material.emissiveColor = color;
        material->material.opacity = opacity;
        auto mesh = std::make_unique<Mesh>();
        mesh->resource = geometry;
        mesh->localBounds = panel.localBounds;
        mesh->hasNormals = true;
        mesh->castShadows = false;
        mesh->materialAsset = material;
        auto node = std::make_unique<SceneNode>(name);
        if (created) *created = node.get();
        node->getTransform().setLocalPosition({0.f, 0.f, camera.position().z - depth});
        node->addMesh(std::move(mesh));
        require(scene.attach(std::move(node)), "fogged transparent layer did not attach");
        return material;
    };
    const glm::vec3 background{.4f, .15f, .5f}, farColor{.2f, .75f, 1.4f}, nearColor{1.2f, .3f, .08f};
    constexpr float backgroundDepth = 4.f, farDepth = 2.8f, nearDepth = 1.6f;
    constexpr float farAlpha = .35f, nearAlpha = .62f;
    const auto backdrop = addLayer("Fog backdrop", backgroundDepth, background, 1.f);
    SceneNode* farNode = nullptr;
    SceneNode* nearNode = nullptr;
    const auto farLayer = addLayer("Far transparent layer", farDepth, farColor, farAlpha, &farNode);
    const auto nearLayer = addLayer("Near transparent layer", nearDepth, nearColor, nearAlpha, &nearNode);
    RenderFrameOptions options;
    options.clearColor = {0.f, 0.f, 0.f, 1.f};
    options.analyticFog.color = {.22f, .45f, .65f};
    options.analyticFog.extinction = .35f;
    options.analyticFog.maxDistance = 6.f;
    options.froxelFog.tileSize = 1;
    const auto invProjection = glm::inverse(camera.getView(float(extent.x) / extent.y).projection);
    const auto viewRay = [&](glm::ivec2 pixel) {
        const auto ndc = 2.f * (glm::vec2(pixel) + .5f) / glm::vec2(extent) - 1.f;
        const auto point = invProjection * glm::vec4(ndc, 0.f, 1.f);
        return glm::vec3(point) / -point.z;
    };
    const auto rayLength = [&](glm::ivec2 pixel) { return glm::length(viewRay(pixel)); };
    const auto reference = [&](glm::ivec2 pixel, bool fog, bool weighted, bool fogTransparent) {
        const auto fogAtDepth = [&](glm::vec3 color, float depth) {
            if (!fog) return color;
            const float transmittance = std::exp(-options.analyticFog.extinction * depth * rayLength(pixel));
            return glm::mix(options.analyticFog.color, color, transmittance);
        };
        const auto opaque = fogAtDepth(background, backgroundDepth);
        const auto farRadiance = fogTransparent ? fogAtDepth(farColor, farDepth) : farColor;
        const auto nearRadiance = fogTransparent ? fogAtDepth(nearColor, nearDepth) : nearColor;
        if (!weighted) return glm::mix(glm::mix(opaque, farRadiance, farAlpha), nearRadiance, nearAlpha);
        const float farWeight = farAlpha * farAlpha * farAlpha;
        const float nearWeight = nearAlpha * nearAlpha * nearAlpha;
        const float coverage = 1.f - (1.f - farAlpha) * (1.f - nearAlpha);
        return glm::mix(opaque, (farWeight * farRadiance + nearWeight * nearRadiance) / (farWeight + nearWeight), coverage);
    };
    const auto checkStage = [&](SceneFogStatus status, bool weighted, bool fogTransparent = true) {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        submitFrame();
        const bool fog = status != SceneFogStatus::Disabled;
        require(frame.color && frame.sceneFog == status && frame.transparentFogDraws == (fog && fogTransparent ? 2u : 0u) &&
            frame.weightedTransparencyDraws == (weighted ? 2u : 0u) &&
            (options.localLighting.mode != LocalLightingMode::Clustered || frame.localLights.clusteredDraws == 3) &&
            renderer.getLastRenderGraphStats().failedPassCount == 0,
            "transparent fog did not publish the expected draw path");
        const auto pixels = readPixels(*frame.color);
        float error = 0.f;
        for (const auto pixel : probes)
            error = (std::max)(error, glm::length(glm::vec3(pixels[pixel.y * extent.x + pixel.x]) -
                reference(pixel, fog, weighted, fogTransparent)));
        require(error < (status == SceneFogStatus::Froxel ? .003f : .0006f),
            "transparent fragments did not integrate fog at their own projected depths");
        return error;
    };

    const auto raw = checkStage(SceneFogStatus::Disabled, false);
    options.analyticFog.enabled = true;
    const auto sortedAnalytic = checkStage(SceneFogStatus::Analytic, false);
    options.froxelFog.enabled = true;
    const auto volumeStatus = volumeAvailable ? SceneFogStatus::Froxel : SceneFogStatus::Analytic;
    const auto sortedVolume = checkStage(volumeStatus, false);
    if (volumeAvailable) {
        options.froxelFog.temporal.enabled = true;
        options.froxelFog.temporal.jitter = false;
        checkStage(SceneFogStatus::Froxel, false);
        checkStage(SceneFogStatus::Froxel, false);
    }
    float weightedError = 0.f;
    const bool weightedSupported = context.supportsColorAttachmentBlend(TextureFormat::RGBA32_Float);
    if (weightedSupported) {
        farLayer->material.weightedTransparency = true;
        nearLayer->material.weightedTransparency = true;
        weightedError = checkStage(volumeStatus, true);
        if (volumeAvailable && context.maxFragmentStorageBuffers() >= 4) {
            // 激活时域雾、分簇灯表和加权透明的组合。视锥外短距灯不改变颜色参考。
            auto* distantLight = static_cast<PointLight*>(scene.AddLight(LightType::Point, {10.f, 6.f, 0.f}, glm::vec3(1.f), 1.f));
            distantLight->setRange(.2f);
            options.localLighting.mode = LocalLightingMode::Clustered;
            weightedError = (std::max)(weightedError, checkStage(volumeStatus, true));
            options.localLighting.mode = LocalLightingMode::Automatic;
        }
        options.froxelFog.enabled = false;
        checkStage(SceneFogStatus::Analytic, true);
        options.analyticFog.enabled = false;
        checkStage(SceneFogStatus::Disabled, true);
    }
    std::cout << backend << " transparent fog CPU RGB errors, raw/sorted analytic/sorted volume/weighted="
        << raw << '/' << sortedAnalytic << '/' << sortedVolume << '/' << weightedError << ", weighted=" << weightedSupported << '\n';

    // 近层改成带吸收的玻璃，远处粒子仍沿直视射线参与覆盖率混合。
    const auto preservedOptions = options;
    const auto preservedFar = farLayer->material;
    const auto preservedNear = nearLayer->material;
    options.exportOpaqueColor = true;
    options.analyticFog.enabled = true;
    options.froxelFog.temporal.enabled = false;
    farLayer->material.weightedTransparency = weightedSupported;
    auto& glass = nearLayer->material;
    glass.weightedTransparency = false;
    glass.transmission = 1.f;
    glass.refractiveIndex = 1.f;
    glass.transmissionThickness = .35f;
    glass.transmissionAbsorption = {.2f, .6f, .85f};
    const auto foggedGlassReference = [&](glm::ivec2 pixel, bool fog) {
        const auto ray = viewRay(pixel);
        const double length = glm::length(ray);
        const auto applyFog = [&](glm::vec3 color, float beginDepth, float endDepth) {
            if (!fog) return color;
            const auto transmissionAlong = [&](glm::dvec3 column) {
                const auto length = glm::length(column);
                const double start = (std::min)(beginDepth * length, double(options.analyticFog.maxDistance));
                const double end = (std::min)(endDepth * length, double(options.analyticFog.maxDistance));
                const double gradient = options.analyticFog.heightFalloff * column.y / length;
                const double eyeExtinction = options.analyticFog.extinction *
                    std::exp(-options.analyticFog.heightFalloff * (camera.position().y - options.analyticFog.referenceHeight));
                // 用双精度直接计算两个距离端点间的密度积分，再合成各层。
                const double integral = std::abs(gradient) < 1e-9 ? end - start :
                    (std::exp(-gradient * start) - std::exp(-gradient * end)) / gradient;
                return std::exp(-eyeExtinction * integral);
            };
            double transmission = transmissionAlong(glm::dvec3(ray));
            if (options.froxelFog.enabled && options.froxelFog.tileSize == 8) {
                // 两个探针均落在完整的四列之间，手算左下列中心，玻璃自身的吸收仍沿片元射线。
                const glm::vec2 lower = pixel == probes[0] ? glm::vec2(20, 12) : glm::vec2(4, 20);
                const auto weight = (glm::vec2(pixel) + .5f - lower) / 8.f;
                transmission = 0.0;
                for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) {
                    const auto center = lower + 8.f * glm::vec2(x, y);
                    const auto ndc = 2.f * center / glm::vec2(extent) - 1.f;
                    const auto point = invProjection * glm::vec4(ndc, 0.f, 1.f);
                    transmission += transmissionAlong(glm::dvec3(point) / -double(point.z))
                        * (x ? weight.x : 1.f - weight.x) * (y ? weight.y : 1.f - weight.y);
                }
            }
            return glm::mix(options.analyticFog.color, color, float(transmission));
        };
        const auto opaque = applyFog(background, 0.f, backgroundDepth);
        const auto particles = glm::mix(opaque, applyFog(farColor, 0.f, farDepth), farAlpha);
        const auto back = applyFog(background, nearDepth + glass.transmissionThickness, backgroundDepth);
        const auto absorption = glm::exp(-glass.transmissionAbsorption * (glass.transmissionThickness * float(length)));
        return glm::mix(particles, applyFog(nearColor + back * absorption, 0.f, nearDepth), nearAlpha);
    };
    const auto glassFrame = [&](SceneFogStatus status, std::uint32_t foggedDraws) {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        submitFrame();
        require(frame.color && frame.opaqueColor && frame.sceneFog == status &&
            frame.transparentTransmissionDraws == 1 && frame.transparentFogDraws == foggedDraws &&
            renderer.getLastRenderGraphStats().failedPassCount == 0, "glass and particles did not publish the expected fog stages");
        const auto snapshot = readPixels(*frame.opaqueColor);
        for (const auto pixel : probes)
            require(glm::length(glm::vec3(snapshot[pixel.y * extent.x + pixel.x]) - backdrop->material.emissiveColor) < .00002f,
                "fogged glass changed the opaque refraction snapshot");
        return readPixels(*frame.color);
    };
    const auto checkGlass = [&](SceneFogStatus status) {
        const bool fog = status != SceneFogStatus::Disabled;
        const auto pixels = glassFrame(status, fog ? 2u : 0u);
        float error = 0.f;
        for (const auto pixel : probes)
            error = (std::max)(error, glm::length(glm::vec3(pixels[pixel.y * extent.x + pixel.x]) - foggedGlassReference(pixel, fog)));
        require(error < (status == SceneFogStatus::Froxel ? .004f : .0006f),
            "glass mixed foreground fog, slab absorption, or background fog twice");
        return error;
    };
    options.analyticFog.enabled = false;
    options.froxelFog.enabled = false;
    const float clearGlass = checkGlass(SceneFogStatus::Disabled);
    options.analyticFog.enabled = true;
    const float analyticGlass = checkGlass(SceneFogStatus::Analytic);
    options.froxelFog.enabled = true;
    const float froxelGlass = checkGlass(volumeStatus);
    const FogEvidence evidence(backend);
    if (evidence && volumeAvailable && weightedSupported) {
        const auto captureOptions = options;
        const auto savedGlass = glass;
        const glm::ivec2 captureExtent{159, 105};
        renderer.resize(captureExtent.x, captureExtent.y);
        options.froxelFog.tileSize = 2;
        options.froxelFog.temporal.enabled = true;
        auto medium = std::make_unique<SceneNode>("Fog crossing the glass and particles");
        auto* mediumNode = medium.get();
        medium->getTransform().setLocalPosition({.32f, 0.f, .32f});
        medium->getTransform().setLocalScale({.75f, .44f, .42f});
        medium->setFogMedium(FogMedium{FogMediumShape::Sphere, 2.5f, {.8f, .5f, .2f}});
        require(scene.attach(std::move(medium)), "glass and particle evidence medium did not attach");
        nearNode->getTransform().setLocalScale({.25f, .28f, 1.f});
        farNode->getTransform().setLocalScale({.24f, .2f, 1.f});
        glass.refractiveIndex = 1.38f;
        for (unsigned frameIndex = 0; frameIndex < 24; ++frameIndex) {
            const float phase = float(frameIndex) / 23.f;
            options.time = phase * 2.f;
            camera.setPosition({-.28f + .56f * phase, 0.f, 3.f});
            nearNode->getTransform().setLocalPosition({-.24f, 0.f, 3.f - nearDepth});
            farNode->getTransform().setLocalPosition({.85f - 1.7f * phase, -.12f, 3.f - farDepth});
            beginFrame();
            const auto frame = renderer.renderFrame(scene, camera, options);
            submitFrame();
            require(frame.color && frame.sceneFog == SceneFogStatus::Froxel && frame.transparentTransmissionDraws == 1 &&
                frame.transparentFogDraws == 2 && frame.weightedTransparencyDraws == 1,
                "mixed glass and particle evidence lost a rendering stage");
            evidence.write("glass-and-particles", frameIndex, captureExtent, readPixels(*frame.color));
        }
        camera.setPosition({0.f, 0.f, 3.f});
        nearNode->getTransform().setLocalScale(glm::vec3(1.f));
        farNode->getTransform().setLocalScale(glm::vec3(1.f));
        nearNode->getTransform().setLocalPosition({0.f, 0.f, 3.f - nearDepth});
        farNode->getTransform().setLocalPosition({0.f, 0.f, 3.f - farDepth});
        mediumNode->setVisible(false);
        renderer.resize(extent.x, extent.y);
        options = captureOptions;
        glass = savedGlass;
    }
    options.froxelFog.enabled = false;
    const auto uniformGlassFog = options.analyticFog;
    options.analyticFog.heightFalloff = .55f;
    options.analyticFog.referenceHeight = .25f;
    options.analyticFog.maxDistance = 3.1f;
    const float clippedHeightGlass = checkGlass(SceneFogStatus::Analytic);
    if (volumeAvailable) {
        options.froxelFog.enabled = true;
        options.froxelFog.tileSize = 8;
        options.analyticFog.heightFalloff = .95f;
        options.analyticFog.maxDistance = 6.f;
        const float tiledError = checkGlass(SceneFogStatus::Froxel);
        std::cout << backend << " tiled fogged glass and particles RGB error=" << tiledError << '\n';
        options.froxelFog.tileSize = 1;
    }
    options.analyticFog = uniformGlassFog;
    options.froxelFog.enabled = true;
    std::cout << backend << " fogged glass and particles CPU RGB errors, clear/analytic/volume/clipped height="
        << clearGlass << '/' << analyticGlass << '/' << froxelGlass << '/' << clippedHeightGlass << '\n';

    if (volumeAvailable) {
        // 雾盒完整落在厚玻璃内部。正视积分透射会下溢，但出射点之后仍能收到未着雾的背景光。
        options.analyticFog.extinction = 0.f;
        glass.opacity = 1.f;
        glass.emissiveColor = glm::vec3(0.f);
        glass.transmissionThickness = .8f;
        farLayer->material.opacity = 0.f;
        const auto addFogBox = [&](const char* name, float firstDepth, float lastDepth, float extinction, float albedo) {
            auto node = std::make_unique<SceneNode>(name);
            auto* box = node.get();
            box->getTransform().setLocalPosition({0.f, 0.f, camera.position().z - .5f * (firstDepth + lastDepth)});
            box->getTransform().setLocalScale({4.f, 4.f, .5f * (lastDepth - firstDepth)});
            box->setFogMedium(FogMedium{FogMediumShape::Box, extinction, glm::vec3(albedo)});
            require(scene.attach(std::move(node)), "glass fixture fog box did not attach");
            return box;
        };
        auto* denseBox = addFogBox("Dense fog inside the glass slab", 1.87f, 2.13f, 150.f, 0.f);
        const auto dense = glassFrame(SceneFogStatus::Froxel, 2);
        const auto pixel = probes.front();
        const auto center = pixel.y * extent.x + pixel.x;
        const auto expected = background * glm::exp(-glass.transmissionAbsorption * glass.transmissionThickness);
        const float denseError = glm::length(glm::vec3(dense[center]) - expected);
        require(denseError < .002f, "near-zero fog transmittance at the exit lost background behind thick glass");

        // 在中心射线上按网格中心判定介质归属，随后以双精度积满这些离散区间。
        const auto boxLength = [&](double firstDepth, double lastDepth) {
            double distance = 0.0;
            double start = 0.0;
            for (std::uint32_t layer = 1; layer <= options.froxelFog.depthSlices; ++layer) {
                const auto end = Camera::nearPlane * std::pow(double(options.analyticFog.maxDistance) / Camera::nearPlane,
                    double(layer) / options.froxelFog.depthSlices);
                const auto midpoint = .5 * (start + end);
                if (firstDepth < midpoint && midpoint < lastDepth) distance += end - start;
                start = end;
            }
            return distance;
        };
        const auto internalLength = boxLength(1.8, 2.12);
        const auto tailLength = boxLength(2.55, 3.5);
        const float interiorExtinction = float(-std::log(.02) / internalLength);
        const float tailAlbedo = .015f;
        constexpr float isotropicSource = 101.f;
        auto* sun = static_cast<DirectionLight*>(scene.AddLight(LightType::Direction,
            {0.f, 0.f, 1.f}, glm::vec3(1.f), isotropicSource * 12.5663706f));
        sun->shadowSettings.width = 0;
        auto* brightInterior = addFogBox("Bright fog inside the glass slab", 1.8f, 2.12f, interiorExtinction, 1.f);
        auto* tail = addFogBox("Scattering behind the bright slab", 2.55f, 3.5f, 1.f, tailAlbedo);
        denseBox->setVisible(false);
        glass.transmissionAbsorption = glm::vec3(0.f);
        options.froxelFog.directionalLighting.enabled = true;
        const auto afterBrightSlab = glassFrame(SceneFogStatus::Froxel, 2);
        const auto tailTransmission = float(std::exp(-tailLength));
        // 局部雾自带反照率源项，再叠加各向同性方向散射。
        const float tailSource = (1.f + isotropicSource) * tailAlbedo;
        const auto expectedTail = background * tailTransmission + glm::vec3(tailSource * (1.f - tailTransmission));
        const float cancellationError = glm::length(glm::vec3(afterBrightSlab[center]) - expectedTail);
        brightInterior->setVisible(false);
        tail->setVisible(false);
        sun->Switch = false;
        denseBox->setVisible(true);
        options.froxelFog.directionalLighting.enabled = false;

        // 出口后的深度覆盖多个体素。高亮背景能放大任一漏积区间的透射误差。
        const auto absorbingLength = boxLength(2.55, 3.6);
        auto* absorbingTail = addFogBox("Absorption after the glass exit", 2.55f, 3.6f, float(30.0 / absorbingLength), 0.f);
        backdrop->material.emissiveColor = glm::vec3(1000000.f);
        const auto afterAbsorption = glassFrame(SceneFogStatus::Froxel, 2);
        const float expectedBright = 1000000.f * float(std::exp(-30.0));
        const float earlyExitError = glm::length(glm::vec3(afterAbsorption[center]) - glm::vec3(expectedBright));
        std::cout << backend << " glass HDR fog RGB errors, dense slab/cancellation/bright background="
            << denseError << '/' << cancellationError << '/' << earlyExitError
            << ", bright background actual/reference=" << afterAbsorption[center].r << '/' << expectedBright << '\n';
        require(cancellationError < .004f && earlyExitError < .0001f, "glass interval lost scattering or skipped HDR absorption");
        backdrop->material.emissiveColor = background;
        denseBox->setVisible(false);
        absorbingTail->setVisible(false);
    }
    options = preservedOptions;
    farLayer->material = preservedFar;
    nearLayer->material = preservedNear;

    shader_test::IncludeSources sources(backend);
    const auto shaderRoot = sources.root / "resources/shaders";
    std::filesystem::create_directories(shaderRoot);
    std::filesystem::copy("resources/shaders", shaderRoot, std::filesystem::copy_options::recursive);
    constexpr auto defaultFragment = "resources/shaders/default_lit.frag";
    std::ifstream original(sources.root / defaultFragment, std::ios::binary);
    require(static_cast<bool>(original), "transparent fog reload fixture source is missing");
    const std::string originalSource((std::istreambuf_iterator<char>(original)), {});
    original.close();
    auto& shaders = assets.getShaderLibrary();
    shaders.setRootPath(sources.root.generic_string());
    options.analyticFog.enabled = true;
    options.froxelFog.enabled = volumeAvailable;
    checkStage(volumeStatus, weightedSupported);

    // 保留雾声明及 include，单独移除实际应用片元雾的代码，模拟成功编译但省略雾合成的热重载。
    auto withoutFog = originalSource;
    const auto apply = withoutFog.find("    vec4 fragmentFog = fogAtTransparentFragment(");
    constexpr std::string_view last = "    emissive *= fragmentFog.a;";
    const auto end = withoutFog.find(last, apply);
    require(apply != std::string::npos && end != std::string::npos, "transparent fog application block could not be located");
    withoutFog.erase(apply, end + last.size() - apply);
    sources.write(defaultFragment, withoutFog);
    shaders.requestReload();
    const float volumeContractError = checkStage(volumeStatus, weightedSupported, false);
    options.froxelFog.enabled = false;
    const float analyticContractError = checkStage(SceneFogStatus::Analytic, weightedSupported, false);
    sources.write(defaultFragment, originalSource);
    shaders.requestReload();
    checkStage(SceneFogStatus::Analytic, weightedSupported);
    std::cout << backend << " transparent fog inactive linked input fallback RGB errors=" << volumeContractError
        << '/' << analyticContractError << '\n';

    constexpr auto fogInclude = "resources/shaders/transparent_fog.glsl";
    std::ifstream originalFog(sources.root / fogInclude, std::ios::binary);
    require(static_cast<bool>(originalFog), "transparent fog reload fixture include is missing");
    const std::string originalFogSource((std::istreambuf_iterator<char>(originalFog)), {});
    originalFog.close();

    // 只改参数名及其引用，GLSL 仍会链接成功，但 CPU 无法再按契约上传最大距离。
    auto renamedFog = originalFogSource;
    constexpr std::string_view maxDistance = "fragmentFogMaxDistance";
    constexpr std::string_view newDistance = "renamedFogMaxDistance";
    std::size_t replacements = 0;
    for (auto position = renamedFog.find(maxDistance); position != std::string::npos;
         position = renamedFog.find(maxDistance, position + newDistance.size())) {
        renamedFog.replace(position, maxDistance.size(), newDistance);
        ++replacements;
    }
    require(replacements > 1, "transparent fog max distance declaration and reads could not be located");
    sources.write(fogInclude, renamedFog);
    shaders.requestReload();
    options.froxelFog.enabled = volumeAvailable;
    const float volumeNameError = checkStage(volumeStatus, weightedSupported, false);
    options.froxelFog.enabled = false;
    const float analyticNameError = checkStage(SceneFogStatus::Analytic, weightedSupported, false);

    // 名称相同但写入形状不同同样应当降级，修改表达式以保证该程序可以成功链接。
    auto wrongTypeFog = originalFogSource;
    const auto declaration = wrongTypeFog.find("vec3 fragmentFogColor;");
    require(declaration != std::string::npos, "transparent analytic fog color declaration could not be located");
    wrongTypeFog.replace(declaration, 4, "vec4");
    constexpr std::string_view colorRead = "fragmentFogColor *";
    constexpr std::string_view widenedColorRead = "fragmentFogColor.rgb *";
    std::size_t colorReads = 0;
    for (auto position = wrongTypeFog.find(colorRead); position != std::string::npos;
         position = wrongTypeFog.find(colorRead, position + widenedColorRead.size())) {
        wrongTypeFog.replace(position, colorRead.size(), widenedColorRead);
        ++colorReads;
    }
    require(colorReads == 2, "transparent analytic fog foreground and background reads could not be located");
    sources.write(fogInclude, wrongTypeFog);
    shaders.requestReload();
    const float analyticTypeError = checkStage(SceneFogStatus::Analytic, weightedSupported, false);

    sources.write(fogInclude, originalFogSource);
    shaders.requestReload();
    const float recoveredAnalytic = checkStage(SceneFogStatus::Analytic, weightedSupported);
    options.froxelFog.enabled = volumeAvailable;
    const float recoveredVolume = checkStage(volumeStatus, weightedSupported);
    std::cout << backend << " transparent fog renamed distance fallback RGB errors, volume/analytic=" << volumeNameError
        << '/' << analyticNameError << ", analytic type=" << analyticTypeError
        << ", recovered analytic/volume=" << recoveredAnalytic << '/' << recoveredVolume << '\n';

    if (volumeAvailable) {
        sources.write("host-fog.vert", R"GLSL(#version 420 core
layout(location = 0) in vec3 position;
uniform mat4 projection;
uniform mat4 view;
uniform mat4 model;
void main() {
    gl_Position = projection * view * model * vec4(position, 1.0);
}
)GLSL");
        sources.write("host-fog.frag", R"GLSL(#version 420 core
uniform sampler3D firstHostVolume;
uniform sampler3D secondHostVolume;
layout(location = 0) out vec4 color;
layout(location = 1) out vec4 bloom;
void main() {
    vec3 first = texelFetch(firstHostVolume, ivec3(0), 0).rgb;
    vec3 second = texelFetch(secondHostVolume, ivec3(0), 0).rgb;
    color = vec4(first.r, second.gb, 1.0);
    bloom = vec4(0.0);
}
)GLSL");
        const ShaderHandle hostHandle("tests/transparent-fog/host-volume");
        shaders.registerPass(hostHandle.name, ShaderPassType::Forward, {
            (sources.root / "host-fog.vert").generic_string(), (sources.root / "host-fog.frag").generic_string(), ""});
        const auto hostShader = shaders.getPassStrict(hostHandle, ShaderPassType::Forward);
        require(hostShader != nullptr, "custom host sampler program could not link");
        constexpr std::uint32_t hostSlot = 17;
        hostShader->use();
        hostShader->setInt("firstHostVolume", hostSlot);
        hostShader->setInt("secondHostVolume", hostSlot + 1);
        const auto hostMaterial = addLayer("Custom transparent host volume", .9f, glm::vec3(0.f), .6f);
        hostMaterial->shader = hostHandle;
        TextureDesc desc;
        desc.kind = TextureKind::ThreeD;
        desc.width = desc.height = desc.depth = 1;
        desc.format = TextureFormat::RGBA16_Float;
        desc.usage = TextureUsage::Storage | TextureUsage::Sampled;
        desc.debugName = "test/host-fog-volume";
        const auto host = context.createTexture(desc);
        const auto initialize = context.createComputePipeline({"test/initialize-host-fog-volume", R"GLSL(#version 430 core
layout(local_size_x = 1) in;
layout(rgba16f, binding = 0) writeonly uniform image3D host;
void main() {
    imageStore(host, ivec3(0), vec4(.375, .625, 1.5, 1.0));
}
)GLSL", {}, {{0, TextureFormat::RGBA16_Float, TextureAccess::StorageWrite, TextureKind::ThreeD}}});
        require(host && initialize, "host volume resources could not be prepared");
        beginFrame();
        require(context.transitionTexture(*host, TextureAccess::StorageWrite, {}) &&
            context.dispatch(*initialize, {}, {1, 1, 1}, {{0, host.get(), {}}}) &&
            context.transitionTexture(*host, TextureAccess::ShaderSample, {}), "host 3D slot texture could not be initialized");
        submitFrame();

        farLayer->material.weightedTransparency = false;
        nearLayer->material.weightedTransparency = false;
        options.froxelFog.enabled = true;
        const auto captureHost = [&](std::uint32_t expectedFogDraws) {
            beginFrame();
            context.bindTexture(hostSlot, host.get(), TextureKind::ThreeD);
            context.bindTexture(hostSlot + 1, host.get(), TextureKind::ThreeD);
            const auto frame = renderer.renderFrame(scene, camera, options);
            submitFrame();
            require(frame.color && frame.sceneFog == SceneFogStatus::Froxel && frame.transparentFogDraws == expectedFogDraws &&
                renderer.getLastRenderGraphStats().failedPassCount == 0, "host fog sampling regression did not exercise the requested paths");
            const auto pixels = readPixels(*frame.color);
            for (const auto pixel : probes)
                require(pixels[pixel.y * extent.x + pixel.x] == glm::vec4(.375f, .625f, 1.5f, 1.f),
                    "a fogged draw overwrote the host volume sampled by the next custom transparent draw");
        };
        captureHost(2);
        if (rejectFogMedium) {
            rejectFogMedium();
            captureHost(1);
            captureHost(2);
        }
        std::cout << backend << " host 3D slots retained their exact color after successful and rejected fog bindings\n";
    }
}

} // 命名空间 volume_test 结束
