#pragma once

#include "compute_buffer_fixture.h"
#include "shader_include_fixture.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Renderer/Lighting/LocalLights.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Scene/SceneRendering.h>
#include <cmath>
#include <functional>
#include <iterator>
#include <limits>

namespace compute_test {

inline glm::vec3 evaluateReferenceLights(const LocalLights& lights, const glm::vec3& position,
    const glm::vec3& camera, float albedo, float roughness, bool fixedOnly) {
    constexpr float pi = 3.14159265359f;
    constexpr float ambient = .03f;
    glm::vec3 color(albedo * ambient);
    const auto V = glm::normalize(camera - position);
    const float alphaSquared = roughness * roughness * roughness * roughness;
    const float k = (roughness + 1.f) * (roughness + 1.f) / 8.f;
    const auto visibility = [k](float cosine) { return cosine / (cosine * (1.f - k) + k); };
    for (std::size_t index = 0; index < lights.data.size(); ++index) {
        const auto& light = lights.data[index];
        const bool spot = light.kind == LocalLightKind::Spot;
        if (fixedOnly && (spot ? index - lights.pointCount >= LocalLights::maxFixedSpots : index >= LocalLights::maxFixedPoints))
            continue;
        const auto displacement = glm::vec3(light.positionRange) - position;
        const float distance = glm::length(displacement);
        if (distance <= .001f || distance >= light.positionRange.w || light.colorIntensity.w <= 0.f) continue;
        const auto L = displacement / distance;
        if (L.z <= 0.f) continue;
        float cone = 1.f;
        if (spot) {
            const float cosine = glm::dot(-L, glm::vec3(light.directionOuterCos));
            const float outer = light.directionOuterCos.w, inner = light.attenuationInnerCos.w;
            if (cosine < outer) continue;
            if (inner > outer) cone = glm::smoothstep(outer, inner, cosine);
        }
        const auto H = glm::normalize(V + L);
        const float fresnel = .04f + .96f * std::pow(1.f - glm::clamp(glm::dot(H, V), 0.f, 1.f), 5.f);
        const float ggxDenominator = 1.f + H.z * H.z * (alphaSquared - 1.f);
        const float distribution = alphaSquared / (pi * ggxDenominator * ggxDenominator);
        const float diffuse = (1.f - fresnel) * albedo / pi;
        const float specular = distribution * visibility(V.z) * visibility(L.z) * fresnel / (4.f * V.z * L.z);
        const auto attenuation = glm::vec3(light.attenuationInnerCos);
        const float denominator = (std::max)(glm::dot(attenuation, glm::vec3(1.f, distance, distance * distance)), .001f);
        const float fade = 1.f - std::pow(distance / light.positionRange.w, 4.f);
        const auto radiance = glm::vec3(light.colorIntensity) * (light.colorIntensity.w * cone * fade * fade / denominator);
        color += (diffuse + specular) * radiance * L.z;
    }
    return color;
}

template<class BeginFrame, class EndFrame, class ReadPixels>
void verifyForwardPlus(RenderContext& context, const char* backend, bool expectClusters,
    BeginFrame beginFrame, EndFrame endFrame, ReadPixels readPixels, const std::function<void()>& rejectFill = {},
    const std::function<void()>& rejectFragmentTransition = {},
    const std::function<unsigned(bool)>& rejectExtraShadowTile = {}) {
    constexpr int size = 65;
    constexpr float opaqueDepth = 1.6f, transparentDepth = .17f, transparentEdge = 23.125f;
    constexpr float opaqueAlbedo = .56f, transparentAlbedo = .74f, roughness = .72f, opacity = .6f;
    AssetManager assets(context, ".");
    Scene scene("Forward+ linear HDR reference");
    const Camera camera({0.f, 0.f, 1.f});
    const auto view = camera.getView(1.f);
    const auto worldFromView = glm::inverse(view.view);
    const auto viewFromClip = glm::inverse(view.projection);
    const auto positionAt = [&](glm::vec2 pixel, float depth) {
        const glm::vec2 ndc = pixel / float(size) * 2.f - 1.f;
        const auto ray = viewFromClip * glm::vec4(ndc, -1.f, 1.f);
        return glm::vec3(worldFromView * glm::vec4(glm::vec3(ray) * (depth / -ray.z), 1.f));
    };
    const auto addSurface = [&](const char* key, float depth, const glm::vec4& edges, float albedo, bool transparent, bool castShadows) {
        MeshAsset mesh;
        mesh.name = key;
        mesh.hasNormals = true;
        const float left = edges.x, bottom = edges.y, right = edges.z, top = edges.w;
        for (const auto& pixel : {glm::vec2(left, bottom), glm::vec2(right, bottom), glm::vec2(right, top), glm::vec2(left, top)}) {
            MeshVertex vertex{};
            vertex.position = positionAt(pixel, depth);
            vertex.normal = {0, 0, 1};
            mesh.vertices.push_back(vertex);
            mesh.localBounds.encapsulate(vertex.position);
        }
        mesh.indices = {0, 1, 2, 0, 2, 3};
        auto surface = std::make_unique<Mesh>();
        surface->resource = assets.loadMeshResource(key, mesh);
        surface->localBounds = mesh.localBounds;
        surface->hasNormals = true;
        surface->castShadows = castShadows;
        auto material = std::make_shared<MaterialAsset>();
        material->material.workflow = MaterialWorkflow::MetallicRoughness;
        material->material.diffuseColor = glm::vec3(albedo);
        material->material.ambientColor = glm::vec3(.03f);
        material->material.roughness = roughness;
        material->material.metallic = 0.f;
        if (transparent) {
            material->material.alphaMode = MaterialAlphaMode::Blend;
            material->material.opacity = opacity;
        }
        surface->materialAsset = std::move(material);
        auto node = std::make_unique<SceneNode>(key);
        require(surface->resource != nullptr, "Forward+ fixture surface upload failed");
        node->addMesh(std::move(surface));
        require(scene.attach(std::move(node)), "Forward+ fixture scene attachment failed");
    };
    addSurface("forward-plus:opaque", opaqueDepth, {-1.f, -1.f, 66.f, 66.f}, opaqueAlbedo, false, false);
    addSurface("forward-plus:transparent", transparentDepth, {-1.f, -1.f, transparentEdge, 66.f}, transparentAlbedo, true, false);

    // 第一盏点光的中心越过眼平面，作用范围仍覆盖透明板，且到不了远处的不透明平面。
    auto* nearLight = static_cast<PointLight*>(scene.AddLight(LightType::Point, positionAt({11.f, 19.f}, -.015f), {0, .8f, 0}, .16f));
    nearLight->setIntensityCandela(.16f);
    nearLight->setRange(.32f);
    nearLight->castShadows = false;
    for (int light = 1; light <= 8; ++light) {
        const bool ninth = light == 8;
        const glm::vec2 pixel = ninth ? glm::vec2(32.f, 49.f) : glm::vec2(8.f + light * 7.f, 7.f + light * 3.f);
        auto* point = static_cast<PointLight*>(scene.AddLight(LightType::Point, positionAt(pixel, .88f), {1, .3f, .1f}, .6f));
        point->setIntensityCandela(ninth ? 3.f : .6f);
        point->setRange(ninth ? 1.35f : 1.05f);
        point->castShadows = false;
    }
    std::array<SpotLight*, 9> spots{};
    for (std::size_t light = 0; light < spots.size(); ++light) {
        const bool ninth = light == 8;
        const glm::vec2 pixel = ninth ? glm::vec2(44.f, 32.f) : glm::vec2(18.f + light * 3.f, 15.f + light * 4.f);
        const auto position = positionAt(pixel, .76f);
        auto* spot = static_cast<SpotLight*>(scene.AddLight(LightType::Spot, position, {.13f, .25f, 1}, .3f));
        spots[light] = spot;
        spot->setDirection(positionAt(pixel, opaqueDepth) - position);
        spot->setCone(12.f, 22.f);
        spot->setRange(1.55f);
        spot->setIntensityCandela(ninth ? 2.f : .3f);
        spot->castShadows = false;
    }

    Renderer renderer(context, assets);
    renderer.resize(size, size);
    const auto lights = collectLocalLights(extractRenderFrameInput(scene));
    const auto pixelIndex = [=](int x, int y) { return y * size + x; };
    const auto reference = [&](int x, int y, bool fixedOnly) {
        const glm::vec2 pixel(x + .5f, y + .5f);
        auto color = evaluateReferenceLights(lights, positionAt(pixel, opaqueDepth), camera.position(), opaqueAlbedo, roughness, fixedOnly);
        if (pixel.x < transparentEdge) {
            const auto overlay = evaluateReferenceLights(lights, positionAt(pixel, transparentDepth),
                camera.position(), transparentAlbedo, roughness, fixedOnly);
            color = glm::mix(color, overlay, opacity);
        }
        return color;
    };
    const auto capture = [&](LocalLightingMode mode, std::uint32_t capacity, const std::function<void()>& inject = {},
        bool exportOpaqueColor = false) {
        RenderFrameOptions options;
        options.localLighting = {mode, capacity};
        options.exportOpaqueColor = exportOpaqueColor;
        beginFrame();
        if (inject) inject();
        const auto frame = renderer.renderFrame(scene, camera, options);
        if (context.backend() == RenderBackend::Vulkan)
            require(!renderer.readLastClusterLightMetrics(), "cluster metrics were exposed before Vulkan submission");
        endFrame();
        require(frame.color != nullptr, "Forward+ fixture scene was not published");
        const auto pixels = readPixels(*frame.color);
        require(pixels.size() == size * size, "Forward+ fixture HDR readback size differs");
        return std::pair{frame, pixels};
    };
    const auto compare = [&](const std::vector<glm::vec4>& pixels, bool fixedOnly) {
        float peakError = 0.f;
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                const float error = glm::length(glm::vec3(pixels[pixelIndex(x, y)]) - reference(x, y, fixedOnly));
                require(std::isfinite(error), "Forward+ HDR comparison encountered a nonfinite sample");
                peakError = (std::max)(peakError, error);
            }
        }
        return peakError;
    };
    const auto [fixedFrame, fixedPixels] = capture(LocalLightingMode::Fixed, 32768);
    const auto& fixed = fixedFrame.localLights;
    const float fixedError = compare(fixedPixels, true);
    require(fixed.applied == LocalLightingMode::Fixed && fixed.clippedPointLights == 1 && fixed.clippedSpotLights == 1 &&
        fixed.fixedDraws == 2 && fixedError < .004f, "fixed light HDR or clipped light counts differed from the CPU reference");
    const auto [automaticFrame, automaticPixels] = capture(LocalLightingMode::Automatic, 32768);
    const auto& automatic = automaticFrame.localLights;
    const float error = compare(automaticPixels, !expectClusters);
    require(error < .004f, ("Forward+ HDR image differed from CPU all-light reference, peak error=" + std::to_string(error)).c_str());
    if (!expectClusters) {
        require(automatic.applied == LocalLightingMode::Fixed && automatic.fallback == LocalLightingFallback::Unsupported &&
            automatic.clippedPointLights == 1 && automatic.clippedSpotLights == 1 && !renderer.readLastClusterLightMetrics(),
            "GL 4.2 did not preserve the clipped fixed path");
        std::cout << backend << " Forward+: OpenGL 4.2 fixed fallback, clipped point / spot=1/1, max HDR error=" << error << '\n';
        return;
    }
    require(automatic.applied == LocalLightingMode::Clustered && automatic.fallback == LocalLightingFallback::None &&
        automatic.clusteredDraws == 2 && !automatic.clippedPointLights && !automatic.clippedSpotLights &&
        automatic.clusterDimensions == glm::uvec3(3, 3, 24), ("normal forward materials did not consume the cluster lists, fallback=" +
        std::to_string(static_cast<int>(automatic.fallback))).c_str());
    const auto fullMetrics = renderer.readLastClusterLightMetrics();
    require(fullMetrics && fullMetrics->requestedIndices == fullMetrics->writtenIndices && !fullMetrics->overflowIndices,
        "complete Forward+ grid was not published after submission");
    const auto [splitFrame, splitPixels] = capture(LocalLightingMode::Automatic, 32768, {}, true);
    require(splitFrame.opaqueColor && splitFrame.localLights.clusteredDraws == 2 && !splitFrame.localLights.fixedDraws &&
        splitFrame.localLights.fallback == LocalLightingFallback::None &&
        std::equal(automaticPixels.begin(), automaticPixels.end(), splitPixels.begin(), [](const auto& combined, const auto& split) {
            return glm::length(combined - split) < .0001f;
        }), "opaque color capture changed Forward+ across the split passes");
    const auto extra = [&](int x, int y) {
        const auto index = pixelIndex(x, y);
        return automaticPixels[index] - fixedPixels[index];
    };
    require(extra(31, 49).r > .1f && extra(32, 49).r > .1f && extra(44, 31).b > .1f && extra(44, 32).b > .1f &&
        automaticPixels[pixelIndex(11, 19)].g > .1f, "ninth light tile boundaries or near-plane transparent lighting were not exercised");

    const auto limited = capture(LocalLightingMode::Clustered, 7).first.localLights;
    const auto limitedMetrics = renderer.readLastClusterLightMetrics();
    require(limited.applied == LocalLightingMode::Clustered && limited.indexCapacity == 7 && limitedMetrics &&
        limitedMetrics->requestedIndices == fullMetrics->requestedIndices && limitedMetrics->writtenIndices == 7 &&
        limitedMetrics->overflowIndices == limitedMetrics->requestedIndices - 7,
        "Forward+ capped grid did not report the expected overflow");
    if (rejectFill) {
        const auto [frame, pixels] = capture(LocalLightingMode::Clustered, 32768, rejectFill);
        const auto& fallback = frame.localLights;
        require(fallback.applied == LocalLightingMode::Fixed && fallback.fallback == LocalLightingFallback::BindingUnavailable &&
            fallback.clippedPointLights == 1 && fallback.clippedSpotLights == 1 && !renderer.readLastClusterLightMetrics() &&
            renderer.getLastRenderGraphStats().failedPassCount == 1 && compare(pixels, true) < .004f,
            "failed fill did not fall back to fixed HDR in the same frame");
    }
    if (rejectFragmentTransition) {
        const auto [frame, pixels] = capture(LocalLightingMode::Clustered, 32768, rejectFragmentTransition);
        const auto& fallback = frame.localLights;
        require(fallback.applied == LocalLightingMode::Fixed && fallback.fallback == LocalLightingFallback::BindingUnavailable &&
            renderer.getLastRenderGraphStats().failedPassCount == 0 && compare(pixels, true) < .004f,
            "unavailable fragment buffer transition did not fall back within the same pass");
        std::cout << backend << " Forward+ fallback: fixed HDR after fill and fragment transition failures\n";
    }

    // 在隔离资源目录制造可编译但偏移不同的片元布局，模拟改动发生在热重载时。
    shader_test::IncludeSources altered(backend);
    constexpr auto fragmentPath = "resources/shaders/default_lit.frag";
    constexpr auto layoutPath = "resources/shaders/lighting/cluster_data.glsl";
    std::string standardLayout, standardFragment;
    for (const auto* path : {"resources/shaders/default_lit.vert", fragmentPath, "resources/shaders/default_lit_blocks.glsl",
            "resources/shaders/depth_only.vert", "resources/shaders/depth_only.frag", layoutPath,
            "resources/shaders/lighting/cluster_common.glsl", "resources/shaders/lighting/cluster_lists.comp"}) {
        std::ifstream file(path, std::ios::binary);
        require(static_cast<bool>(file), "could not open the Forward+ layout fixture source");
        std::string source(std::istreambuf_iterator<char>(file), {});
        if (std::string_view(path) == fragmentPath) standardFragment = source;
        if (std::string_view(path) == layoutPath) {
            standardLayout = source;
            const std::string_view declaration = "buffer ClusterIndices { uint values[];";
            const auto offset = source.find(declaration);
            require(offset != std::string::npos, "could not locate the cluster index declaration");
            source.replace(offset, declaration.size(), "buffer ClusterIndices { uvec4 extra[2]; uint values[];");
        }
        altered.write(path, source);
    }
    assets.getShaderLibrary().setRootPath(altered.root.generic_string());
    for (const std::uint32_t capacity : {7u, 32768u}) {
        const auto [frame, pixels] = capture(LocalLightingMode::Clustered, capacity);
        require(frame.localLights.applied == LocalLightingMode::Fixed &&
            frame.localLights.fallback == LocalLightingFallback::ShaderUnavailable && compare(pixels, true) < .004f &&
            renderer.getLastRenderGraphStats().failedPassCount == 0 && !renderer.readLastClusterLightMetrics(),
            "incompatible cluster shader layout did not preserve fixed shading");
    }
    std::cout << backend << " Forward+ fallback: fixed HDR for 32-byte index offset with capacities 7 and 32768\n";

    // 行主序默认值应由共享块覆盖。相机沿 Z 平移，转置会丢失视深中的平移量。
    constexpr std::string_view layoutInclude = "#include \"lighting/cluster_data.glsl\"";
    const auto include = standardFragment.find(layoutInclude);
    require(include != std::string::npos, "could not locate the shared cluster buffer include");
    standardFragment.insert(include + layoutInclude.size(), "\nlayout(column_major) buffer;");
    standardFragment.insert(include, "layout(row_major) buffer;\n");
    altered.write(fragmentPath, standardFragment);
    altered.write(layoutPath, standardLayout);
    assets.getShaderLibrary().requestReload();
    const auto [columnMajor, columnMajorPixels] = capture(LocalLightingMode::Clustered, 32768);
    const float translatedError = compare(columnMajorPixels, false);
    require(columnMajor.localLights.applied == LocalLightingMode::Clustered && translatedError < .004f,
        ("fragment default matrix order changed translated cluster lookup, peak error=" + std::to_string(translatedError)).c_str());
    std::cout << backend << " Forward+ layout: translated camera and row-major default, max linear HDR error=" << translatedError << '\n';

    assets.getShaderLibrary().setRootPath(".");
    const auto restored = capture(LocalLightingMode::Clustered, 32768).first;
    require(restored.localLights.applied == LocalLightingMode::Clustered, "restoring the standard layout did not restore Forward+");

    if (rejectExtraShadowTile) {
        // 第一盏聚光的遮挡落在挡板左侧。第九盏聚光只在分簇图集申请第二块瓦片。
        const auto fixedSpotPosition = positionAt({54.f, 45.5f}, .60f);
        auto& light = *spots.front();
        light.setPosition(fixedSpotPosition);
        light.setDirection(positionAt({35.5f, 45.5f}, opaqueDepth) - fixedSpotPosition);
        light.setRange(4.f);
        light.setIntensityCandela(6.f);
        addSurface("forward-plus:shadow-blocker", 1.05f, {38.f, 39.f, 45.f, 52.f}, .2f, false, true);
        const int shadedProbe = pixelIndex(35, 45);
        const float unshadowed = capture(LocalLightingMode::Fixed, 32768).second[shadedProbe].b;
        light.castShadows = true;
        spots.back()->castShadows = true;
        const auto [shadowedFrame, shadowedPixels] = capture(LocalLightingMode::Fixed, 32768);
        const auto& shadows = shadowedFrame.localShadows;
        require(shadows.requestedTiles == 1 && shadows.renderedTiles + shadows.reusedTiles == 1 &&
            unshadowed - shadowedPixels[shadedProbe].b > .05f, "fixed local shadow fixture did not cover the receiver");

        const auto before = rejectExtraShadowTile(true);
        const auto control = capture(LocalLightingMode::Clustered, 32768).first;
        const auto afterControl = rejectExtraShadowTile(true);
        require(control.localShadows.requestedTiles == 2 && afterControl == before + 1 &&
            renderer.getLastRenderGraphStats().failedPassCount == 1, "extra shadow tile failure was not exercised in the control");
        const auto [fallback, fallbackPixels] = capture(LocalLightingMode::Clustered, (std::numeric_limits<std::uint32_t>::max)());
        require(rejectExtraShadowTile(false) == afterControl && fallback.localLights.fallback == LocalLightingFallback::GridUnavailable &&
            fallback.localLights.applied == LocalLightingMode::Fixed && renderer.getLastRenderGraphStats().failedPassCount == 0 &&
            fallback.localShadows.requestedTiles == shadows.requestedTiles &&
            fallback.localShadows.renderedTiles + fallback.localShadows.reusedTiles == shadows.renderedTiles + shadows.reusedTiles &&
            fallback.localShadows.budgetRejectedTiles == shadows.budgetRejectedTiles &&
            fallback.localShadows.atlasExtent == shadows.atlasExtent &&
            std::equal(fallbackPixels.begin(), fallbackPixels.end(), shadowedPixels.begin(), [](const auto& left, const auto& right) {
                return glm::length(left - right) < .004f;
            }), "invalid grid retained the extra shadow tile or lost the fixed HDR shadow");
        std::cout << backend << " Forward+ fallback: grid failure preserves one fixed local shadow, probe blue="
                  << shadowedPixels[shadedProbe].b << " vs unshadowed=" << unshadowed << '\n';
    }
    std::cout << backend << " Forward+: 65x65 max linear HDR error=" << error << ", fixed error=" << fixedError
              << ", ninth point border red=" << extra(31, 49).r << '/' << extra(32, 49).r
              << ", ninth spot border blue=" << extra(44, 31).b << '/' << extra(44, 32).b
              << ", near transparent green=" << automaticPixels[pixelIndex(11, 19)].g
              << ", capacity 7 overflow=" << limitedMetrics->overflowIndices << '\n';
}

} // 命名空间 compute_test 结束
