#pragma once

#include "analytic_fog_fixture.h"
#include "shader_include_fixture.h"

namespace volume_test {

template<class BeginFrame, class EndFrame, class ReadPixels>
void verifyFroxelFog(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, EndFrame endFrame, ReadPixels readPixels, const std::function<void()>& failIntegration = {},
    const std::function<unsigned()>& countLiveImages = {}) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const glm::ivec2 extent{41, 25};
    Camera camera({0.f, 2.f, 3.f});
    shader_test::IncludeSources shaderFiles(backend);
    const auto shaderRoot = shaderFiles.root / "resources/shaders";
    std::filesystem::create_directories(shaderRoot);
    std::filesystem::copy("resources/shaders", shaderRoot, std::filesystem::copy_options::recursive);
    AssetManager assets(context, shaderFiles.root.generic_string());
    Renderer renderer(context, assets);
    renderer.resize(extent.x, extent.y);
    Scene scene("Froxel fog reference");
    addFogReferencePanel(scene, assets);

    RenderFrameOptions options;
    options.clearColor = {.08f, .12f, .24f, .65f};
    auto& fog = options.analyticFog;
    fog.enabled = true;
    fog.color = {.32f, .62f, 1.15f};
    fog.extinction = .23f;
    fog.referenceHeight = camera.position().y;
    fog.maxDistance = 6.35f;
    auto& volume = options.froxelFog;
    volume.tileSize = 1;
    volume.exportIntegrated = true;
    const auto render = [&](SceneFogStatus status, unsigned failures = 0) {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        std::cout << backend << " froxel stage: " << sceneFogStatusText(frame.sceneFog) << ", "
                  << froxelFogFallbackText(frame.froxelFog.fallback) << '\n';
        require(frame.color && frame.sceneFog == status && renderer.getLastRenderGraphStats().failedPassCount == failures,
            "froxel fog did not publish the expected frame");
        return frame;
    };
    const auto uniformAnalytic = readPixels(*render(SceneFogStatus::Analytic).color);
    fog.enabled = false;
    volume.enabled = true;
    constexpr auto format = TextureFormat::RGBA16_Float;
    constexpr auto kind = TextureKind::ThreeD;
    if (!context.supportsStorageImageFormat(format, kind)) {
        const auto fallback = render(SceneFogStatus::Analytic);
        require(fallback.froxelFog.fallback == FroxelFogFallback::ComputeUnavailable && !fallback.integratedFogVolume &&
            readPixels(*fallback.color) == uniformAnalytic, "unavailable 3D compute did not retain the analytic fallback");
        return;
    }

    const auto maxRgbError = [](const auto& reference, const auto& result) {
        require(reference.size() == result.size(), "froxel and analytic readback extents differ");
        float error = 0.f;
        for (std::size_t i = 0; i < reference.size(); ++i)
            error = (std::max)(error, glm::length(glm::vec3(reference[i]) - glm::vec3(result[i])));
        return error;
    };
    const auto uniformFrame = render(SceneFogStatus::Froxel);
    const auto uniformVolume = uniformFrame.integratedFogVolume;
    require(uniformVolume && uniformVolume->desc().kind == kind &&
        uniformFrame.froxelFog.extent == glm::uvec3(glm::uvec2(extent), volume.depthSlices) && uniformVolume->depth() == volume.depthSlices &&
        uniformFrame.froxelFog.imageBytes == std::uint64_t(extent.x) * extent.y * volume.depthSlices * 16,
        "froxel extent or paired image budget did not match the active volume");
    const float uniformError = maxRgbError(uniformAnalytic, readPixels(*uniformFrame.color));
    std::cout << backend << " uniform froxel/analytic max RGB error=" << uniformError << '\n';
    require(uniformError < .002f, "uniform froxel did not match analytic fog");

    // 一层网格把表面放在首段内。该段远端透射低于半精度的最小非零值。
    camera.setPosition({0.f, 2.f, .5f});
    fog.extinction = 5.f;
    volume.depthSlices = 1;
    fog.enabled = true;
    volume.enabled = false;
    const auto denseAnalytic = readPixels(*render(SceneFogStatus::Analytic).color);
    fog.enabled = false;
    volume.enabled = true;
    const auto denseFog = readPixels(*render(SceneFogStatus::Froxel).color);
    const float denseError = maxRgbError(denseAnalytic, denseFog);
    const auto center = (extent.y / 2) * extent.x + extent.x / 2;
    std::cout << backend << " dense froxel at 0.5 m, reference T=" << std::exp(-.5f * fog.extinction)
        << ", max RGB error=" << denseError << ", center R analytic/volume=" << denseAnalytic[center].r
        << '/' << denseFog[center].r << '\n';
    camera.setPosition({0.f, 2.f, 3.f});
    fog.extinction = .23f;
    volume.depthSlices = 64;
    const auto columnFrame = render(SceneFogStatus::Froxel);
    const auto* columnTexture = columnFrame.integratedFogVolume;
    require(columnTexture, "could not restore the 64-slice fog column after the dense test");

    const ComputePipelineDesc probeDesc{"tests/fog-column", R"glsl(#version 430 core
layout(local_size_x = 8) in;
layout(rgba16f, binding = 1) readonly uniform image3D integrated;
layout(std430, binding = 0) writeonly buffer Column { vec4 levels[]; } result;
void main() {
    ivec3 extent = imageSize(integrated);
    int z = int(gl_GlobalInvocationID.x);
    if (z < extent.z) result.levels[z] = imageLoad(integrated, ivec3(extent.xy / 2, z));
}
)glsl", {{0, BufferAccess::StorageWrite}}, {{1, format, TextureAccess::StorageRead, kind}}};
    const auto probe = context.createComputePipeline(probeDesc);
    std::vector<glm::vec4> column(volume.depthSlices);
    const BufferRange range{0, column.size() * sizeof(glm::vec4)};
    const auto readback = context.createBuffer({range.byteSize, BufferUsage::Storage, BufferHostAccess::Readback, "tests/fog-column"});
    require(probe && readback, "froxel column readback unavailable");
    beginFrame();
    require(context.transitionTexture(*columnTexture, TextureAccess::StorageRead, {}) &&
        context.dispatch(*probe, {{0, readback.get(), range}}, {(volume.depthSlices + 7) / 8, 1, 1}, {{1, columnTexture, {}}}) &&
        context.transitionBuffer(*readback, range, BufferAccess::StorageWrite, BufferAccess::HostRead), "could not copy the integrated froxel column");
    endFrame();
    require(context.readBuffer(*readback, range, column.data()), "could not read accumulated scattering and transmittance");
    float columnError = 0.f;
    for (unsigned i = 0; i < column.size(); ++i) {
        const float distance = Camera::nearPlane * std::pow(fog.maxDistance / Camera::nearPlane, float(i + 1) / volume.depthSlices);
        const float transmittance = std::exp(-fog.extinction * distance);
        const auto expected = glm::vec4((1.f - transmittance) * fog.color, transmittance);
        columnError = (std::max)(columnError, glm::length(column[i] - expected));
        if (i) require(column[i].a <= column[i - 1].a, "froxel column transmittance increased with distance");
    }
    std::cout << backend << " froxel integrated " << column.size() << " levels, error=" << columnError << ", far T=" << column.back().a << '\n';
    require(columnError < .0015f, "integrated froxel column did not match Beer-Lambert");

    fog.heightFalloff = 1.65f;
    volume.enabled = false;
    fog.enabled = true;
    const auto heightAnalytic = readPixels(*render(SceneFogStatus::Analytic).color);
    fog.enabled = false;
    volume.enabled = true;
    volume.depthSlices = 3;
    const float coarse = maxRgbError(heightAnalytic, readPixels(*render(SceneFogStatus::Froxel).color));
    volume.depthSlices = 64;
    const float fine = maxRgbError(heightAnalytic, readPixels(*render(SceneFogStatus::Froxel).color));
    std::cout << backend << " height froxel RGB convergence 3/64=" << coarse << '/' << fine << '\n';
    require(fine < .008f && fine < coarse * .5f, "height fog did not converge as the froxel grid was refined");

    if (countLiveImages) require(countLiveImages() == 2, "expected two allocated fog images");
    volume.imageBudgetBytes = 1;
    const auto budgetFallback = render(SceneFogStatus::Analytic);
    require(budgetFallback.froxelFog.fallback == FroxelFogFallback::ImageBudgetExceeded && !budgetFallback.integratedFogVolume &&
        readPixels(*budgetFallback.color) == heightAnalytic, "over-budget fog grid did not fall back to analytic");
    if (countLiveImages) {
        std::cout << backend << " fog textures after lowering budget: " << countLiveImages() << '\n';
        require(countLiveImages() == 0, "fog image cache retained its two native textures after lowering the budget");
    }
    volume.imageBudgetBytes = FroxelFogOptions{}.imageBudgetBytes;
    const auto restoredBudget = render(SceneFogStatus::Froxel);
    if (countLiveImages) require(countLiveImages() == 2, "expected two recreated fog images");
    std::cout << backend << " fog budget raise recovered the original volume" << '\n';
    require(restoredBudget.froxelFog.extent == glm::uvec3(glm::uvec2(extent), 64) && restoredBudget.integratedFogVolume,
        "fog budget raise did not recover the original grid");
    if (failIntegration) {
        failIntegration();
        const auto unavailable = render(SceneFogStatus::Analytic, 1);
        require(!unavailable.integratedFogVolume && unavailable.froxelFog.fallback == FroxelFogFallback::Unavailable &&
            readPixels(*unavailable.color) == heightAnalytic, "failed integration did not preserve analytic fog");
    }
    volume.tileSize = 8;
    renderer.resize(53, 27);
    volume.enabled = false;
    fog.enabled = true;
    const auto resizedAnalytic = readPixels(*render(SceneFogStatus::Analytic).color);
    fog.enabled = false;
    volume.enabled = true;
    const auto resized = render(SceneFogStatus::Froxel);
    require(resized.froxelFog.extent == glm::uvec3(7, 4, 64) && resized.integratedFogVolume && resized.integratedFogVolume->width() == 7,
        "froxel fog did not rebuild the grid for a resized odd viewport");
    auto& shaders = assets.getShaderLibrary();
    const ShaderHandle composite(ShaderLibrary::AnalyticFogShaderName(), {"ENGINE_FROXEL_FOG"});
    const ShaderHandle integrate(ShaderLibrary::FroxelFogIntegrateShaderName(), {"ENGINE_FOG_INTEGRATE"});
    const auto originalComposite = shaders.getPassStrict(composite, ShaderPassType::Forward);
    const auto originalIntegration = shaders.getComputePass(integrate);
    require(originalComposite && originalIntegration, "fog reload lacked initial programs");
    const auto oldRevision = originalComposite->programRevision();
    // 只改深度 include 的子文件，核对捕获的是编译实际使用的传递依赖。
    constexpr auto opticsPath = "resources/shaders/analytic_fog.glsl";
    std::ifstream opticsInput(shaderFiles.root / opticsPath, std::ios::binary);
    const std::string originalOptics((std::istreambuf_iterator<char>(opticsInput)), {});
    require(!originalOptics.empty(), "could not load the isolated fog optics contract");
    opticsInput.close();
    shaderFiles.write(opticsPath, originalOptics +
        "\n#ifdef ENGINE_FROXEL_FOG\n#error Intentional froxel composite failure\n#endif\n");
    shaders.requestReload();
    // 保留旧图形程序，明确证明两个成功代际在下一帧重新配对前分开。
    beginFrame();
    const auto rejected = renderer.renderFrame(scene, camera, options);
    endFrame();
    require(shaders.getComputePass(integrate) != originalIntegration && originalComposite->programRevision() == oldRevision,
        "fog reload did not publish only the new compute programs");
    std::cout << backend << " fog reload with retained composite: " << sceneFogStatusText(rejected.sceneFog) << ", "
        << froxelFogFallbackText(rejected.froxelFog.fallback) << '\n';
    require(rejected.color && rejected.sceneFog == SceneFogStatus::Analytic && !rejected.integratedFogVolume &&
        rejected.froxelFog.fallback == FroxelFogFallback::ShaderUnavailable && readPixels(*rejected.color) == resizedAnalytic,
        "mismatched fog shaders did not keep the exact analytic fallback");
    shaderFiles.write(opticsPath, originalOptics);
    shaders.requestReload();
    const auto recovered = render(SceneFogStatus::Froxel);
    require(recovered.integratedFogVolume && originalComposite->programRevision() != oldRevision,
        "matching froxel programs did not resume after hot reload");
    require(denseError < .002f, "dense segment did not match analytic fog at the opaque surface");
    volume.enabled = false;
    const auto noFog = readPixels(*render(SceneFogStatus::Disabled).color);
    volume.enabled = true;
    fog.extinction = 0.f;
    const auto zeroFog = render(SceneFogStatus::Disabled);
    require(!zeroFog.integratedFogVolume && readPixels(*zeroFog.color) == noFog, "zero extinction did not bypass froxel fog exactly");
}

} // 命名空间 volume_test 结束
