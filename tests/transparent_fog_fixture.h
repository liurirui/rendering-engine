#pragma once

#include "analytic_fog_fixture.h"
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
    const Camera camera({0.f, 0.f, 3.f});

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
    const auto addLayer = [&](const char* name, float depth, glm::vec3 color, float opacity) {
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
        node->getTransform().setLocalPosition({0.f, 0.f, camera.position().z - depth});
        node->addMesh(std::move(mesh));
        require(scene.attach(std::move(node)), "fogged transparent layer did not attach");
        return material;
    };
    const glm::vec3 background{.4f, .15f, .5f}, farColor{.2f, .75f, 1.4f}, nearColor{1.2f, .3f, .08f};
    constexpr float backgroundDepth = 4.f, farDepth = 2.8f, nearDepth = 1.6f;
    constexpr float farAlpha = .35f, nearAlpha = .62f;
    addLayer("Fog backdrop", backgroundDepth, background, 1.f);
    const auto farLayer = addLayer("Far transparent layer", farDepth, farColor, farAlpha);
    const auto nearLayer = addLayer("Near transparent layer", nearDepth, nearColor, nearAlpha);
    RenderFrameOptions options;
    options.clearColor = {0.f, 0.f, 0.f, 1.f};
    options.analyticFog.color = {.22f, .45f, .65f};
    options.analyticFog.extinction = .35f;
    options.analyticFog.maxDistance = 6.f;
    options.froxelFog.tileSize = 1;
    const auto invProjection = glm::inverse(camera.getView(float(extent.x) / extent.y).projection);
    const auto rayLength = [&](glm::ivec2 pixel) {
        const auto ndc = 2.f * (glm::vec2(pixel) + .5f) / glm::vec2(extent) - 1.f;
        const auto point = invProjection * glm::vec4(ndc, 0.f, 1.f);
        return glm::length(glm::vec3(point) / -point.z);
    };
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
    const auto colorRead = wrongTypeFog.find("fragmentFogColor * opacity");
    require(declaration != std::string::npos && colorRead != std::string::npos,
        "transparent analytic fog color declaration and read could not be located");
    wrongTypeFog.insert(colorRead + std::string_view("fragmentFogColor").size(), ".rgb");
    wrongTypeFog.replace(declaration, 4, "vec4");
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
