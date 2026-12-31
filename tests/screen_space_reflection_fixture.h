#pragma once

#include "compute_buffer_fixture.h"
#include "mesh_upload_fixture.h"
#include "hdr_test_source.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Base/Light.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include <RHI/Shader.h>
#include <algorithm>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <string>

namespace surface_test {

template<class BeginFrame, class EndFrame, class ReadPixels>
void verifyScreenSpaceReflection(realtimerenderingengine::RenderContext& context, const char* backend, bool supportsTrace,
    BeginFrame beginFrame, EndFrame endFrame, ReadPixels readPixels, const std::function<void()>& failComposite = {},
    const std::function<void()>& rejectTerms = {}, const std::function<void()>& failApply = {},
    const std::function<void()>& failMeasurement = {}, const std::uint64_t* drawCount = nullptr) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const glm::ivec2 extent(121, 79);
    Camera camera({0.f, 0.f, 3.f});
    const auto view = camera.getView(float(extent.x) / extent.y);
    AssetManager assets(context, ".");
    auto& shaders = assets.getShaderLibrary();
    shader_test::IncludeSources reflectionSources(backend);
    const auto copySource = [&](const char* file) {
        const auto original = std::filesystem::path("resources/shaders") / file;
        std::ifstream input(original, std::ios::binary);
        require(input.good(), "could not open the original SSR shader source");
        const std::string source{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        reflectionSources.write(file, source);
        return source;
    };
    const ShaderHandle traceProgram(ShaderLibrary::ScreenSpaceReflectionShaderName());
    const auto surfaceSource = copySource("screen_space_reflection_surface.glsl");
    copySource("screen_space_reflection.frag");
    shaders.registerPass(traceProgram.name, ShaderPassType::Forward, {"resources/shaders/fullscreen.vert",
        (reflectionSources.root / "screen_space_reflection.frag").generic_string(), ""});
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
        auto instance = Mesh::fromAsset(assets.loadProceduralMesh(name, mesh));
        require(instance != nullptr, "SSR fixture mesh could not upload");
        instance->publishSourceMaterial(material);
        instance->castShadows = false;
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
    const auto render = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        if (options.screenSpaceReflection.measureTrace && context.recordingSubmission())
            require(!renderer.readLastScreenSpaceReflectionMetrics(), "SSR returned counts before submission");
        endFrame();
        return frame;
    };
    const auto capture = [&](unsigned expectedFailures = 0) {
        const auto frame = render();
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == expectedFailures, "SSR fixture did not publish scene HDR");
        return frame;
    };
    const auto baseline = capture();
    require(!baseline.screenSpaceReflectionTrace && !renderer.readLastScreenSpaceReflectionMetrics(),
        "default rendering published unrequested SSR diagnostics");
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
        options.screenSpaceReflection.enabled = true;
        options.screenSpaceReflection.measureTrace = true;
        const auto unsupported = capture();
        require(!unsupported.screenSpaceReflectionTrace && !unsupported.screenSpaceReflectionApplied && unsupported.sceneDepth &&
            !renderer.readLastScreenSpaceReflectionMetrics(),
            "unavailable SSR lost its base scene depth");
        verifyUnchangedHdr(unsupported);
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

    // 首次合成时不导出快照，不能依赖其他全屏效果预先创建四边形。
    options.screenSpaceReflection.enabled = true;
    const auto directFrame = capture();
    const auto directColor = readPixels(*directFrame.color);
    const auto directCalls = drawCount ? *drawCount : 0;
    options.exportOpaqueColor = true;
    const auto exported = capture();
    require(directFrame.screenSpaceReflectionApplied && !directFrame.opaqueColor &&
        exported.screenSpaceReflectionApplied && exported.opaqueColor && readPixels(*exported.color) == directColor &&
        readTrace(exported) == trace, "SSR changed when requesting the opaque snapshot");
    if (drawCount) {
        std::cout << "SSR draws without/with snapshot=" << directCalls << '/' << *drawCount << std::endl;
        require(directCalls + 1 == *drawCount, "SSR made an unrequested full-screen copy");
    }
    options.exportOpaqueColor = false;
    if (drawCount) {
        // 关闭独立追踪导出后允许一次写出三项。完整 HDR 须与分开绘制逐像素一致。
        options.screenSpaceReflection.exportTrace = false;
        const auto combined = capture();
        require(combined.screenSpaceReflectionApplied && *drawCount < directCalls &&
            readPixels(*combined.color) == directColor, "combined SSR did not save draws or changed HDR");
        options.screenSpaceReflection.exportTrace = true;
    }
    options.screenSpaceReflection.enabled = false;

    // 只保留镜面作为发射追踪的表面。发光板虽过粗，仍可被镜面射线命中。
    lamp.second->material.roughness = 1.f;
    const auto receiverFirst = view.viewProjection() * glm::vec4(receiver - glm::vec3(.22f, .30f, 0.f), 1.f);
    const auto receiverLast = view.viewProjection() * glm::vec4(receiver + glm::vec3(.22f, .30f, 0.f), 1.f);
    const auto pixelBound = [&](const glm::vec4& corner) {
        return glm::ivec2(glm::ceil((glm::vec2(corner) / corner.w * .5f + .5f) * glm::vec2(extent) - .5f));
    };
    const auto covered = pixelBound(receiverLast) - pixelBound(receiverFirst);
    const auto expectedEligible = static_cast<std::uint32_t>(covered.x * covered.y);
    options.screenSpaceReflection.measureTrace = true;
    const auto measuredFrame = capture();
    const auto measuredTrace = readTrace(measuredFrame);
    const auto measuredHdr = readPixels(*measuredFrame.color);
    const auto countHits = [](const auto& pixels) {
        return static_cast<std::uint32_t>(std::count_if(pixels.begin(), pixels.end(), [](const auto& pixel) { return pixel.a > 0.f; }));
    };
    const auto measured = renderer.readLastScreenSpaceReflectionMetrics();
    if (measured) std::cout << backend << " SSR visible hit/miss/eligible=" << measured->hitPixels << '/' << measured->missedPixels << '/'
        << measured->eligiblePixels() << ", raw hits=" << countHits(measuredTrace) << ", projected coverage=" << expectedEligible << '\n';
    require(measured && measured->eligiblePixels() == expectedEligible && measured->hitPixels == countHits(measuredTrace) &&
        measured->hitPixels > 0 && measured->missedPixels > 0, "SSR measurement did not match projected coverage and trace hits");
    options.screenSpaceReflection.exportTrace = false;
    const auto statsOnly = capture();
    const auto statsOnlyCounts = renderer.readLastScreenSpaceReflectionMetrics();
    require(!statsOnly.screenSpaceReflectionTrace && !statsOnly.screenSpaceReflectionApplied && statsOnlyCounts &&
        readPixels(*statsOnly.color) == measuredHdr &&
        statsOnlyCounts->hitPixels == measured->hitPixels && statsOnlyCounts->missedPixels == measured->missedPixels,
        "SSR measurement depended on trace export or applied composition");
    lamp.second->material.roughness = .12f;
    options.screenSpaceReflection.measureTrace = false;
    options.screenSpaceReflection.exportTrace = true;

    mirror.second->material.roughness = .65f;
    const auto rough = readTrace(capture())[offset];
    require(rough.a > .3f && rough.b > .05f && rough.b < hit.b * .8f, "roughness did not choose filtered opaque HDR");
    mirror.second->material.roughness = .12f;
    transparent.first->getTransform().setLocalPosition(emitter + glm::vec3(0.f, 0.f, .03f));
    const auto overlayFrame = capture();
    const auto overlayTrace = readTrace(overlayFrame);
    require(glm::length(overlayTrace[offset] - hit) < .0001f, "transparent color or depth entered the SSR trace");

    transparent.first->getTransform().setLocalPosition(emitter + glm::vec3(5.f, 0.f, .03f));
    auto& mirrorMaterial = mirror.second->material;
    mirrorMaterial.diffuseColor = glm::vec3(.8f);
    mirrorMaterial.ambientColor = glm::vec3(0.f);
    mirrorMaterial.metallic = 1.f;
    // 方向光靠近镜面反射方向并略偏离峰值，便于在有限 HDR 误差内对照直接镜面光。
    const auto lightDirection = -glm::normalize(towardEmitter + glm::vec3(0.f, .15f, 0.f));
    auto& direct = *scene.addDirectionalLight(lightDirection, glm::vec3(.65f), 1.6f).getLight();
    options.exportOpaqueColor = true;
    const glm::vec3 noProbe(readPixels(*capture().color)[offset]);
    require(noProbe.b > mirrorMaterial.emissiveColor.b + .001f, "SSR fixture did not get directional specular");

    shader_test::IncludeSources environment(backend);
    const glm::vec3 probeRadiance(2.f, .25f, .125f);
    shader_test::writeRadianceHdr(environment, "ssr-probe.hdr", 32, 16, [&](int, int) { return probeRadiance; });
    scene.setEnvironmentHdrPath((environment.root / "ssr-probe.hdr").generic_string());
    const auto probeOnly = capture();
    const auto probeHdr = readPixels(*probeOnly.color);
    const glm::vec3 probeContribution = glm::vec3(probeHdr[offset]) - noProbe;
    require(probeContribution.r > .5f, "SSR fixture did not get the red environment specular");
    options.screenSpaceReflection.enabled = true;
    if (failComposite) {
        failComposite();
        const auto failed = capture(1);
        const auto failedHdr = readPixels(*failed.color);
        require(!failed.screenSpaceReflectionApplied && failed.screenSpaceReflectionTrace && failed.opaqueColor && failed.sceneDepth &&
            failedHdr == probeHdr && readPixels(*failed.opaqueColor) == probeHdr, "failed SSR composition did not preserve probe HDR");
        std::cout << backend << " SSR composition failure retained full probe HDR and opaque depth\n";
    }
    if (rejectTerms) {
        options.screenSpaceReflection.enabled = false;
        options.screenSpaceAo.enabled = true;
        const auto withAo = capture();
        require(withAo.appliedScreenSpaceAo.has_value(), "SSR failure fixture did not establish an AO reference");
        const auto withAoHdr = readPixels(*withAo.color);
        options.screenSpaceReflection.enabled = true;
        rejectTerms();
        const auto withoutTerms = capture();
        require(!withoutTerms.screenSpaceReflectionApplied && withoutTerms.appliedScreenSpaceAo.has_value() &&
            withoutTerms.screenSpaceReflectionTrace && readPixels(*withoutTerms.color) == withAoHdr,
            "unavailable SSR terms disabled AO or trace or changed scene HDR");
        std::cout << backend << " unavailable SSR terms preserved AO, trace and original HDR\n";
        options.screenSpaceAo.enabled = false;
    }
    options.screenSpaceReflection.measureTrace = true;
    const auto composed = capture();
    options.screenSpaceReflection.measureTrace = false;
    require(composed.screenSpaceReflectionApplied && composed.opaqueColor && composed.sceneDepth, "SSR composition did not publish");
    const auto composedTrace = readTrace(composed);
    const auto composedCounts = renderer.readLastScreenSpaceReflectionMetrics();
    require(composedCounts && composedCounts->hitPixels == countHits(composedTrace) && composedCounts->hitPixels > 0,
        "SSR composition did not publish measurements of the applied trace");
    const auto raw = composedTrace[offset];
    const auto composedHdr = readPixels(*composed.color);
    const auto composedPixel = composedHdr[offset];
    const auto opaquePixel = readPixels(*composed.opaqueColor)[offset];
    if (failMeasurement) {
        options.screenSpaceReflection.measureTrace = true;
        failMeasurement();
        const auto withoutCounts = capture(1);
        require(!renderer.readLastScreenSpaceReflectionMetrics() && withoutCounts.screenSpaceReflectionApplied &&
            readTrace(withoutCounts) == composedTrace && readPixels(*withoutCounts.color)[offset] == composedPixel,
            "failed SSR measurement affected reflection composition or reused old counts");
        options.screenSpaceReflection.measureTrace = false;
        std::cout << backend << " failed SSR measurement preserved the trace and applied composition\n";
    }

    const auto traceShader = shaders.getPassStrict(traceProgram, ShaderPassType::Forward);
    const ShaderHandle countProgram(traceProgram.name, {"ENGINE_SSR_COUNT_TILE 16"});
    const auto countShader = shaders.getPassStrict(countProgram, ShaderPassType::Forward);
    require(traceShader && countShader, "SSR reload fixture did not start with both diagnostic variants");
    const auto traceRevision = traceShader->programRevision();
    const auto countRevision = countShader->programRevision();
    std::string strictSurface = surfaceSource;
    const std::string threshold = "roughness >= roughnessLimit";
    const auto thresholdPosition = strictSurface.find(threshold);
    require(thresholdPosition != std::string::npos, "SSR reload fixture could not locate the roughness threshold");
    // 用更低的粗糙度门限排除原镜面，只让追踪变体拒绝新的共享源码。
    strictSurface.replace(thresholdPosition, threshold.size(), "roughness >= min(roughnessLimit, .05)");
    reflectionSources.write("screen_space_reflection_surface.glsl", strictSurface +
        "\n#ifndef ENGINE_SSR_COUNT_TILE\n#error Intentional SSR trace variant failure\n#endif\n");
    shaders.requestReload();
    options.screenSpaceReflection.measureTrace = true;
    const auto mixedRevision = capture();
    const auto staleCounts = renderer.readLastScreenSpaceReflectionMetrics();
    std::cout << backend << " SSR mismatched reload retained trace hits=" << countHits(readTrace(mixedRevision))
              << ", measurement available=" << bool(staleCounts) << '\n';
    require(traceShader->programRevision() == traceRevision && countShader->programRevision() != countRevision &&
        mixedRevision.screenSpaceReflectionApplied && readPixels(*mixedRevision.color) == composedHdr &&
        readTrace(mixedRevision) == composedTrace && !staleCounts, "SSR measurement mixed two source revisions after a failed reload");

    reflectionSources.write("screen_space_reflection_surface.glsl", strictSurface);
    shaders.requestReload();
    const auto matchedRevision = capture();
    const auto strictCounts = renderer.readLastScreenSpaceReflectionMetrics();
    require(traceShader->programRevision() != traceRevision && countHits(readTrace(matchedRevision)) == 0 && strictCounts &&
        strictCounts->eligiblePixels() == 0, "SSR measurement did not recover when both variants accepted the new source");
    reflectionSources.write("screen_space_reflection_surface.glsl", surfaceSource);
    shaders.requestReload();
    const auto restored = capture();
    const auto restoredCounts = renderer.readLastScreenSpaceReflectionMetrics();
    require(restoredCounts && restoredCounts->eligiblePixels() == composedCounts->eligiblePixels() &&
        restoredCounts->hitPixels == composedCounts->hitPixels && readTrace(restored) == composedTrace,
        "SSR measurement did not recover the original trace and counts");
    options.screenSpaceReflection.measureTrace = false;

    // 平坦已知的探针辐亮度给出 BRDF 响应。纯金属的基准环境贡献只有镜面项。
    const auto response = probeContribution / probeRadiance;
    const auto expected = glm::vec3(probeHdr[offset]) + raw.a * (glm::vec3(raw) * response - probeContribution);
    require(glm::length(glm::vec3(composedPixel) - expected) < .04f && composedPixel.r + .3f < probeHdr[offset].r &&
        composedPixel.b > probeHdr[offset].b + .8f && opaquePixel == composedPixel && composedPixel.a == probeHdr[offset].a,
        "SSR did not replace only the measured probe contribution");
    std::cout << backend << " SSR probe red / composed red=" << probeHdr[offset].r << '/' << composedPixel.r
              << ", composed blue / analytic=" << composedPixel.b << '/' << expected.b << '\n';
    options.screenSpaceReflection.exportTrace = false;
    const auto withoutTraceExport = capture();
    require(withoutTraceExport.screenSpaceReflectionApplied && !withoutTraceExport.screenSpaceReflectionTrace &&
        readPixels(*withoutTraceExport.color)[offset] == composedPixel, "SSR composition required the diagnostic export");
    options.screenSpaceReflection.exportTrace = true;

    transparent.first->getTransform().setLocalPosition(receiver + glm::vec3(0.f, 0.f, .04f));
    const auto glass = capture();
    const auto glassColor = readPixels(*glass.color)[offset];
    require(readPixels(*glass.opaqueColor)[offset] == opaquePixel, "SSR opaque export included transparent lighting");
    options.exportOpaqueColor = false;
    const auto directGlass = capture();
    require(directGlass.screenSpaceReflectionApplied && !directGlass.opaqueColor &&
        readPixels(*directGlass.color)[offset] == glassColor, "direct SSR saw the transparent layer");
    options.exportOpaqueColor = true;
    options.screenSpaceReflection.enabled = false;
    const auto glassProbe = readPixels(*capture().color)[offset];
    const glm::vec3 expectedChange = glm::vec3(composedPixel - probeHdr[offset]) * (1.f - transparent.second->material.opacity);
    require(glm::length(glm::vec3(glassColor - glassProbe) - expectedChange) < .001f,
        "transparent draw did not load the HDR after SSR");
    bool applyPreservedFrame = true;
    if (failApply) {
        options.screenSpaceAo.enabled = true;
        const auto glassWithAo = capture();
        const auto glassWithAoHdr = readPixels(*glassWithAo.color);
        const auto opaqueWithAoHdr = readPixels(*glassWithAo.opaqueColor);
        options.screenSpaceReflection.enabled = true;
        failApply();
        const auto failedApply = render();
        applyPreservedFrame = failedApply.color && !failedApply.screenSpaceReflectionApplied && failedApply.opaqueColor &&
            failedApply.screenSpaceReflectionTrace && failedApply.sceneDepth && failedApply.appliedScreenSpaceAo &&
            readPixels(*failedApply.color) == glassWithAoHdr && readPixels(*failedApply.opaqueColor) == opaqueWithAoHdr;
        std::cout << backend << " SSR final copy failure published HDR=" << bool(failedApply.color)
                  << ", preserved glass/AO/trace/depth=" << applyPreservedFrame << '\n';
        options.screenSpaceAo.enabled = false;
    }
    transparent.first->getTransform().setLocalPosition(emitter + glm::vec3(5.f, 0.f, .03f));
    options.screenSpaceReflection.enabled = true;
    camera.setOrientation(-86.f, 0.f);
    const auto turnedView = camera.getView(float(extent.x) / extent.y);
    const auto turnedClip = turnedView.viewProjection() * glm::vec4(receiver, 1.f);
    const glm::ivec2 turnedPixel((glm::vec2(turnedClip) / turnedClip.w * .5f + .5f) * glm::vec2(extent));
    const auto turned = readTrace(capture())[turnedPixel.y * extent.x + turnedPixel.x];
    require(turned.b > 1.f && turned.a > .5f, "camera turn lost the on-screen reflection");
    std::cout << backend << " SSR after camera turn blue=" << turned.b << ", confidence=" << turned.a << '\n';
    camera.setOrientation(-90.f, 0.f);
    lamp.first->getTransform().setLocalPosition(emitter + glm::vec3(5.f, 0.f, 0.f));
    options.screenSpaceReflection.measureTrace = true;
    const auto offscreen = capture();
    const auto miss = readTrace(offscreen)[offset];
    const auto missColor = readPixels(*offscreen.color)[offset];
    require(miss == glm::vec4(0.f) && missColor == probeHdr[offset], "offscreen emitter did not fall back exactly to the probe");
    const auto offscreenCounts = renderer.readLastScreenSpaceReflectionMetrics();
    require(offscreen.screenSpaceReflectionApplied && offscreenCounts && offscreenCounts->hitPixels == 0 &&
        offscreenCounts->missedPixels == expectedEligible, "SSR offscreen sample did not report full probe fallback");
    std::cout << backend << " SSR offscreen hit/miss/eligible=" << offscreenCounts->hitPixels << '/'
              << offscreenCounts->missedPixels << '/' << offscreenCounts->eligiblePixels() << '\n';
    mirrorMaterial.roughness = 1.f;
    capture();
    const auto empty = renderer.readLastScreenSpaceReflectionMetrics();
    require(empty && empty->eligiblePixels() == 0, "SSR measurement counted ineligible pixels or reported stale counts");
    mirrorMaterial.roughness = .12f;
    options.screenSpaceReflection.measureTrace = false;
    capture();
    require(!renderer.readLastScreenSpaceReflectionMetrics(), "SSR measurement leaked into a frame that did not request it");

    lamp.first->getTransform().setLocalPosition(emitter);
    environment.write("reflection-incompatible.frag", R"SHADER(#version 420 core
in VS_OUT {
    vec3 FragPos;
    vec3 Normal;
    vec2 TexCoords;
    vec2 TexCoords1;
    vec4 FragPosLightSpace;
    mat3 TBN;
} fs_in;
layout(location = 0) out vec4 color;
#ifdef ENGINE_NORMAL_ROUGHNESS
void main() {
    vec3 N = normalize(fs_in.Normal);
    vec2 oct = N.xy / (abs(N.x) + abs(N.y) + abs(N.z));
    color = vec4(oct * .5 + .5, .12, 1.0);
}
#else
layout(location = 1) out vec4 bloom;
uniform vec3 emissiveColor;
void main() {
    color = vec4(vec3(.45, .3, .2) + emissiveColor, 1.0);
    bloom = vec4(.6, .1, .8, 1.0);
}
#endif
)SHADER");
    // 宿主沿用内置技术名，仅实现法线输出。其前向 HDR 和泛光没有 SSR 材质数据语义。
    AssetManager customAssets(context, ".");
    ShaderPassDesc replacement{"resources/shaders/default_lit.vert", (environment.root / "reflection-incompatible.frag").generic_string(), ""};
    replacement.supportsNormalRoughness = true;
    customAssets.getShaderLibrary().registerPass(ShaderLibrary::DefaultLitShaderName(), ShaderPassType::Forward, replacement);
    Renderer customRenderer(context, customAssets);
    customRenderer.resize(extent.x, extent.y);
    const auto renderReplacement = [&](bool enabled) {
        options.screenSpaceReflection.enabled = enabled;
        beginFrame();
        const auto frame = customRenderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && frame.sceneDepth && customRenderer.getLastRenderGraphStats().failedPassCount == 0,
            "same-name replacement did not produce the base scene");
        return frame;
    };
    const auto replacementBase = readPixels(*renderReplacement(false).color);
    const auto replacementSsr = renderReplacement(true);
    const auto replacementTrace = readTrace(replacementSsr)[offset];
    const auto replacementSsrHdr = readPixels(*replacementSsr.color);
    const bool keptCustomBase = !replacementSsr.screenSpaceReflectionApplied && replacementSsrHdr == replacementBase &&
        replacementTrace.b > 1.f && replacementTrace.a > .5f;
    std::cout << backend << " SSR custom normals-only shader HDR blue=" << replacementBase[offset].b << '/'
              << replacementSsrHdr[offset].b << ", trace confidence=" << replacementTrace.a
              << ", applied=" << replacementSsr.screenSpaceReflectionApplied << '\n';
    require(applyPreservedFrame, "failed SSR final copy did not preserve sorted transparency, AO, trace and depth");
    require(keptCustomBase, "SSR treated a custom shader's HDR and bloom outputs as reflection terms");

    lamp.first->getTransform().setLocalPosition(emitter + glm::vec3(5.f, 0.f, 0.f));
    options.screenSpaceReflection.enabled = false;
    options.exportOpaqueColor = false;
    scene.setEnvironmentHdrPath({});
    direct.intensity = 0.f;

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
    options.screenSpaceReflection.enabled = true;
    options.screenSpaceReflection.measureTrace = true;
    const auto withPreference = capture();
    require((context.backend() == RenderBackend::OpenGL ? withPreference.sceneSamples > 1 && withPreference.sceneDepthResolved :
        withPreference.sceneSamples == 1 && withPreference.sceneSampleFallback == SceneSampleFallback::Reflection) &&
        withPreference.screenSpaceReflectionTrace && withPreference.screenSpaceReflectionApplied &&
        renderer.readLastScreenSpaceReflectionMetrics(), "MSAA preference suppressed SSR");
    // 单独请求诊断不应改变光栅采样。
    options.screenSpaceReflection.enabled = false;
    const auto multisampled = capture();
    if (multisampled.sceneSamples > 1) require(!multisampled.screenSpaceReflectionTrace && !multisampled.screenSpaceReflectionApplied &&
        !renderer.readLastScreenSpaceReflectionMetrics(),
        "multisampled frame unexpectedly traced without scene depth");
    std::cout << backend << " SSR sharp / rough blue=" << hit.b << '/' << rough.b << ", rough confidence=" << rough.a
              << ", offscreen confidence=" << miss.a << ", MSAA=" << multisampled.sceneSamples << '\n';

    // 在右侧构造指向左上方的近竖直射线。跨过 x=880 时，沿主轴多走
    // 0.001 像素仍不足以改变横坐标的浮点表示，重新向下取整会落回原格。
    const glm::ivec2 wide(960, 540);
    renderer.resize(wide.x, wide.y);
    const auto wideView = camera.getView(float(wide.x) / wide.y);
    const auto at = [&](float x, float y, float z) {
        const float unit = 2.f * z / (wide.y * wideView.projection[1][1]);
        return camera.position() + glm::vec3((x - wide.x * .5f) * unit, (y - wide.y * .5f) * unit, -z);
    };
    const auto side = at(880.5f, 140.5f, 3.f);
    const auto source = at(879.5f, 300.5f, 3.65f);
    const auto sideNormal = glm::normalize(glm::normalize(source - side) - glm::normalize(side - camera.position()));
    const auto sideMirror = addPanel("ssr:side", side, {.22f, .15f}, sideNormal, glm::vec3(0.f), 1.f);
    addPanel("ssr:side-emitter", source, {.095f, .1f}, {0, 0, 1}, {0.f, 0.f, 4.f}, 1.f);
    options.sceneSamples = 1;
    options.screenSpaceReflection.exportTrace = true;
    // 相邻两条窄板让该列父格包住射线的深度区间，但不挡住屏幕中的反射目标。
    addPanel("ssr:side-near", at(890.f, 225.f, 2.f), {.002f, .32f}, {0, 0, 1}, glm::vec3(0.f), 1.f);
    addPanel("ssr:side-far", at(893.f, 225.f, 7.f), {.01f, 1.2f}, {0, 0, 1}, glm::vec3(0.f), 1.f);
    const auto sideFrame = capture();
    require(sideFrame.screenSpaceReflectionTrace, "side mirror did not publish SSR");
    const auto sideHit = readPixels(*sideFrame.screenSpaceReflectionTrace)[140 * wide.x + 880];
    require(sideHit.b > 2.f && sideHit.a > .5f, "near-vertical SSR ray stalled at the edge of a Hi-Z cell");

    // 同一块粗糙接收面跨过发光板投影的轮廓。即使失去中心射线，像素覆盖范围内
    // 仍能收到部分蓝光。远离轮廓的区域和接收面外的背景不应被涂蓝。
    sideMirror.second->material.diffuseColor = glm::vec3(.9f);
    sideMirror.second->material.metallic = 1.f;
    sideMirror.second->material.roughness = .46f;
    const auto noReflection = readPixels(*capture().color);
    options.screenSpaceReflection.enabled = true;
    const auto blurred = capture();
    require(blurred.screenSpaceReflectionTrace && blurred.screenSpaceReflectionApplied, "rough SSR fixture did not composite");
    const auto roughTrace = readPixels(*blurred.screenSpaceReflectionTrace);
    const auto hdr = readPixels(*blurred.color);
    const int row = 140 * wide.x;
    int edge = 880;
    while (edge > 840 && roughTrace[row + edge].a > 0.f) --edge;
    const float middle = hdr[row + 880].b - noReflection[row + 880].b;
    const float outside = hdr[row + edge].b - noReflection[row + edge].b;
    std::cout << "SSR rough edge x=" << edge << " blue outside/center=" << outside << '/' << middle << '\n';
    require(edge > 855 && edge < 878 && middle > .05f && outside > .02f * middle && outside < .85f * middle &&
        hdr[row + 840] == noReflection[row + 840] && hdr[row + 825] == noReflection[row + 825],
        "rough SSR coverage was binary or leaked outside the receiver");

    // 在命中区前面加同法线、同粗糙度的窄板。只靠颜色或法线会把后面的蓝光抹上来。
    const auto strip = addPanel("ssr:foreground", at(880.5f, 140.5f, 1.5f), {.004f, .04f},
        sideNormal, glm::vec3(0.f), 1.f);
    strip.second->material = sideMirror.second->material;
    options.screenSpaceReflection.enabled = false;
    const auto stripBase = readPixels(*capture().color);
    options.screenSpaceReflection.enabled = true;
    const auto coveredFrame = capture();
    require(coveredFrame.screenSpaceReflectionApplied && coveredFrame.screenSpaceReflectionTrace,
        "foreground SSR fixture did not publish");
    const auto coveredTrace = readPixels(*coveredFrame.screenSpaceReflectionTrace);
    const auto coveredHdr = readPixels(*coveredFrame.color);
    require(coveredTrace[row + 880].a == 0.f && coveredTrace[row + 876].a > .5f &&
        coveredHdr[row + 880] == stripBase[row + 880], "rough SSR spread across a depth discontinuity");
}

} // 命名空间 surface_test 结束
