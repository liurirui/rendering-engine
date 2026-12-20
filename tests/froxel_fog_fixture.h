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
    const auto addMedium = [&](const char* name, glm::vec3 position, glm::vec3 scale, FogMedium medium, SceneNode* parent = nullptr) {
        auto node = std::make_unique<SceneNode>(name);
        auto* instance = node.get();
        instance->getTransform().setLocalPosition(position);
        instance->getTransform().setLocalScale(scale);
        instance->setFogMedium(medium);
        require(scene.attach(std::move(node), parent), "could not attach a fog medium fixture");
        return instance;
    };
    const auto uniformAnalytic = readPixels(*render(SceneFogStatus::Analytic).color);
    fog.enabled = false;
    volume.enabled = true;
    constexpr auto format = TextureFormat::RGBA16_Float;
    constexpr auto kind = TextureKind::ThreeD;
    if (!context.supportsStorageImageFormat(format, kind)) {
        volume.localLighting.enabled = true;
        volume.debugView = FroxelDebugView::Density;
        const auto fallback = render(SceneFogStatus::Analytic);
        require(fallback.froxelFog.fallback == FroxelFogFallback::ComputeUnavailable && !fallback.integratedFogVolume &&
            !fallback.froxelDebugColor && !fallback.froxelFog.debugSlice &&
            fallback.froxelFog.localLighting == FroxelLocalLightingStatus::Unavailable &&
            readPixels(*fallback.color) == uniformAnalytic, "unavailable 3D compute did not retain the analytic fallback");
        volume.enabled = false;
        fog.extinction = 0.f;
        const auto clear = readPixels(*render(SceneFogStatus::Disabled).color);
        addMedium("Low-tier local fog", {0.f, 2.f, 2.f}, glm::vec3(.5f), {FogMediumShape::Box, .8f});
        volume.enabled = true;
        const auto localOnly = render(SceneFogStatus::Disabled);
        require(localOnly.froxelFog.fallback == FroxelFogFallback::ComputeUnavailable && !localOnly.integratedFogVolume &&
            readPixels(*localOnly.color) == clear, "unsupported local-only fog did not preserve the scene");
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
    const auto readColumn = [&](const Texture2D& texture) {
        beginFrame();
        require(context.transitionTexture(texture, TextureAccess::StorageRead, {}) &&
            context.dispatch(*probe, {{0, readback.get(), range}}, {(volume.depthSlices + 7) / 8, 1, 1}, {{1, &texture, {}}}) &&
            context.transitionBuffer(*readback, range, BufferAccess::StorageWrite, BufferAccess::HostRead), "could not copy the integrated froxel column");
        endFrame();
        require(context.readBuffer(*readback, range, column.data()), "could not read accumulated scattering and transmittance");
    };
    readColumn(*columnTexture);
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

    // 用实际覆盖区间的中点列出参考射线，不复用着色器中的列索引算法。
    const auto verifyReconstruction = [&](int width, int height, float falloff) {
        renderer.resize(width, height);
        volume.enabled = false;
        const auto clear = readPixels(*render(SceneFogStatus::Disabled).color);
        volume.tileSize = 8;
        fog.heightFalloff = falloff;
        volume.enabled = true;
        const auto pixels = readPixels(*render(SceneFogStatus::Froxel).color);
        const auto view = camera.getView(float(width) / height);
        const auto centers = [](int size) {
            std::vector<float> values;
            for (int i = 0; i < size; i += 8) values.push_back(.5f * (i + (std::min)(i + 8, size)));
            return values;
        };
        const auto xs = centers(width), ys = centers(height);
        const auto interpolate = [](const auto& points, float p, auto sample) {
            if (p <= points.front()) return sample(points.front());
            if (p >= points.back()) return sample(points.back());
            const auto b = std::upper_bound(points.begin(), points.end(), p);
            const auto a = b - 1;
            return glm::mix(sample(*a), sample(*b), double((p - *a) / (*b - *a)));
        };
        float worst = 0.f, step = 0.f;
        unsigned panel = 0;
        for (int y = 0; y < height; ++y) {
            glm::vec3 previousError{};
            for (int x = 0; x < width; ++x) {
                const auto i = y * width + x;
                const bool surface = clear[i].r > 1.f;
                panel += surface;
                // 各邻列都截在当前像素的面板视深（3 米）或天空远限。
                const auto transmission = [&](float cx, float cy) {
                    const auto ndc = glm::vec2(cx / width, cy / height) * 2.f - 1.f;
                    const auto world = view.worldPointFromNdc(glm::vec3(ndc, 0.f));
                    require(world.has_value(), "invalid fog reference column");
                    const auto ray = glm::normalize(glm::dvec3(*world - camera.position()));
                    const double distance = surface ? (std::min)(-3.0 / ray.z, double(fog.maxDistance)) : fog.maxDistance;
                    // 射线起点就在参考高度，可直接积分指数高度密度。
                    const double t = -falloff * ray.y * distance;
                    return std::exp(-fog.extinction * distance * (t == 0.0 ? 1.0 : std::expm1(t) / t));
                };
                const auto value = interpolate(ys, y + .5f, [&](float cy) {
                    return interpolate(xs, x + .5f, [&](float cx) { return transmission(cx, cy); });
                });
                const auto error = glm::vec3(pixels[i]) - glm::mix(fog.color, glm::vec3(clear[i]), float(value));
                worst = (std::max)(worst, glm::length(error));
                if (x && x % 8 == 0) step = (std::max)(step, glm::length(error - previousError));
                previousError = error;
            }
        }
        std::cout << backend << " reconstructed fog " << width << 'x' << height << ", falloff=" << falloff
                  << ", panel=" << panel << ", max RGB and boundary step errors=" << worst << '/' << step << '\n';
        require(panel > 0 && panel < pixels.size(), "fog test lacks a depth edge");
        require(worst < .004f && step < .003f, "fog reconstruction disagrees with column integrals at the fragment depth");
    };
    verifyReconstruction(137, 89, .85f);
    verifyReconstruction(137, 89, 0.f);
    verifyReconstruction(5, 73, .85f);
    renderer.resize(extent.x, extent.y);
    fog.heightFalloff = 1.65f;
    volume.tileSize = 1;
    render(SceneFogStatus::Froxel);

    if (countLiveImages) require(countLiveImages() == 2, "expected two allocated fog images");
    volume.imageBudgetBytes = 1;
    const auto budgetFallback = render(SceneFogStatus::Analytic);
    require(budgetFallback.froxelFog.fallback == FroxelFogFallback::ImageBudgetExceeded && !budgetFallback.integratedFogVolume &&
        readPixels(*budgetFallback.color) == heightAnalytic, "over-budget fog grid did not fall back to analytic");
    if (countLiveImages) {
        std::cout << backend << " fog textures after lowering budget: " << countLiveImages() << '\n';
        require(countLiveImages() == 0, "fog image cache retained its two native textures after lowering the budget");
    }
    // 41×25，3 像素瓦片正好占 14×9 列。手动模式不能擅自改瓦片，自适应也不能突破上限。
    volume.budgetTileLimit = 8;
    require(render(SceneFogStatus::Analytic).froxelFog.fallback == FroxelFogFallback::ImageBudgetExceeded,
        "automatic tile size ignored an impossibly small budget");
    volume.imageBudgetBytes = 14u * 9u * 64u * 16u;
    const auto fitted = render(SceneFogStatus::Froxel).froxelFog;
    require(fitted.extent == glm::uvec3(14, 9, 64) && fitted.tileSize == 3 && volume.tileSize == 1 &&
        fitted.imageBytes == volume.imageBudgetBytes, "automatic tile size missed the exact budget");
    volume.budgetTileLimit = 2;
    require(render(SceneFogStatus::Analytic).froxelFog.fallback == FroxelFogFallback::ImageBudgetExceeded,
        "automatic tile size exceeded the configured limit");
    volume.budgetTileLimit = 0;
    require(render(SceneFogStatus::Analytic).froxelFog.fallback == FroxelFogFallback::ImageBudgetExceeded,
        "manual tile size changed to fit the budget");
    volume.tileSize = 4;
    require(render(SceneFogStatus::Froxel).froxelFog.tileSize == 4, "manual tile size did not take precedence");
    volume.tileSize = 1;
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

    renderer.resize(extent.x, extent.y);
    volume.tileSize = 1;
    fog.heightFalloff = 0.f;
    const auto background = readPixels(*render(SceneFogStatus::Disabled).color);
    // 12 毫米的片层远薄于第 44 层的跨度。沿轴线移动时球和盒的完整弦长都恒为 12 毫米。
    FogMedium thin{FogMediumShape::Box, 50.f, {.8f, .65f, .55f}, 0.f, 2.f, FogDensityProfile{}};
    auto* sheet = addMedium("Thin fog", {0, 2, 1}, {-1.f, 1.f, .006f}, thin);
    // 只有局部介质，全局消光为零。预算仅够原始网格的两张 RGBA16F，翻倍光栅时不能丢失雾。
    if (context.backend() == RenderBackend::OpenGL) {
        const auto budget = volume.imageBudgetBytes;
        volume.imageBudgetBytes = std::uint64_t(extent.x) * extent.y * volume.depthSlices * 16u;
        options.sceneSamples = 4;
        auto empty = thin;
        empty.extinction = 0.f;
        sheet->setFogMedium(empty);
        require(render(SceneFogStatus::Disabled).sceneSampleFallback != SceneSampleFallback::Fog,
            "zero local extinction stole MSAA");
        sheet->setFogMedium(thin);
        const auto start = render(SceneFogStatus::Froxel);
        const auto localPixels = readPixels(*start.color);
        const auto center = background.size() / 2;
        require(localPixels[center] != background[center] && start.sceneSamples > 1 && start.sceneDepthResolved,
            "local-only fog did not survive the MSAA request");
        for (auto scale : {SsaaScale::Double, SsaaScale::OneAndHalf}) {
            options.ssaa.scale = scale;
            const auto frame = render(SceneFogStatus::Froxel);
            require(frame.appliedSsaa == scale && frame.sceneSamples == 1 &&
                frame.sceneSampleFallback == SceneSampleFallback::Ssaa && frame.froxelFog.tileSize == 2 &&
                frame.froxelFog.imageBytes <= volume.imageBudgetBytes && frame.froxelFog.localMediaCount == 1 &&
                frame.color->width() == extent.x && frame.color->height() == extent.y &&
                readPixels(*frame.color)[center] != background[center], "SSAA lost local fog or exceeded the original volume budget");
        }
        options.ssaa.scale = SsaaScale::Off;
        const auto restored = render(SceneFogStatus::Froxel);
        require(restored.froxelFog.tileSize == 1 && restored.sceneSamples == start.sceneSamples &&
            restored.sceneDepthResolved && volume.tileSize == 1 && readPixels(*restored.color) == localPixels,
            "leaving SSAA did not restore the local fog image");
        options.sceneSamples = 1;
        volume.imageBudgetBytes = budget;
    }
    const float boundary = Camera::nearPlane * std::pow(fog.maxDistance / Camera::nearPlane, 44.f / 64.f);
    const auto farSample = [&] {
        const auto frame = render(SceneFogStatus::Froxel);
        require(frame.integratedFogVolume && frame.froxelFog.localMediaCount == 1, "missing thin fog volume");
        readColumn(*frame.integratedFogVolume);
        return column.back();
    };
    float thinError = 0.f;
    for (auto shape : {FogMediumShape::Box, FogMediumShape::Sphere}) {
        thin.shape = shape;
        thin.profile->feather = 0.f;
        sheet->setFogMedium(thin);
        for (int step = -6; step <= 6; ++step) {
            sheet->getTransform().setLocalPosition({0.f, 2.f, 3.f - boundary - .01f * step});
            const auto value = farSample();
            thinError = (std::max)(thinError, std::abs(value.a - std::exp(-.6f)));
            require(glm::vec3(value) == glm::vec3(0.f), "unlit fog introduced radiance");
        }
        require(thinError < .001f, "a thin fog segment disappeared or gained mass across a layer");
        thin.profile->feather = 1.f;
        sheet->setFogMedium(thin);
        // smoothstep 在半径 [0, 1] 上的平均值是 1/2。
        require(std::abs(farSample().a - std::exp(-.3f)) < .005f, "feather did not attenuate a thin chord");
    }
    thin.noiseStrength = 1.f;
    thin.profile->ambient = .25f;
    sheet->setFogMedium(thin);
    const auto still = farSample();
    options.time = 4.f;
    require(still == farSample() && still.r > 0.f, "stationary fog changed with scene time or lost ambient input");
    thin.profile->velocity = {.28f, -.11f, .04f};
    sheet->setFogMedium(thin);
    const auto advected = farSample();
    options.time = 0.f;
    require(std::abs(advected.a - still.a) > .002f && farSample() == still, "flow did not reproduce its state at tick zero");
    thin.profile->feather = -1.f;
    sheet->setFogMedium(thin);
    require(readPixels(*render(SceneFogStatus::Disabled).color) == background, "invalid profile entered local fog");
    thin.profile->feather = .6f;
    sheet->setFogMedium(thin);
    volume.tileSize = 8;
    renderer.resize(1921, 1081);
    const auto large = render(SceneFogStatus::Froxel);
    const auto bytes = std::uint64_t(241) * 136 * 64 * 16;
    require(large.froxelFog.extent == glm::uvec3(241, 136, 64) && large.froxelFog.imageBytes == bytes
        && large.froxelFog.temporal == FroxelTemporalStatus::Disabled, "incorrect large fog grid or allocation");
    std::cout << backend << " thin fog max T error=" << thinError << ", static/flow T=" << still.a << '/' << advected.a
              << ", 1921x1081 grid=241x136x64 bytes=" << large.froxelFog.imageBytes << '\n';
    sheet->setVisible(false);
    renderer.resize(extent.x, extent.y);
    volume.tileSize = 1;
    auto parentNode = std::make_unique<SceneNode>("Fog box parent");
    auto* parent = parentNode.get();
    parent->getTransform().setLocalPosition({0.f, 2.f, 2.f});
    require(scene.attach(std::move(parentNode)), "could not attach parent of local fog");
    const FogMedium box{FogMediumShape::Box, .45f, {.2f, .8f, .4f}};
    const FogMedium sphere{FogMediumShape::Sphere, .95f, {.85f, .25f, .75f}, .7f, 1.5f};
    const auto* boxNode = addMedium("Mirrored fog box", {}, {-.65f, .55f, .75f}, box, parent);
    auto* sphereNode = addMedium("Noisy fog sphere", {.11f, 1.86f, 1.1f}, {.73f, .67f, .55f}, sphere);
    addMedium("Offscreen fog", {60.f, 2.f, 1.f}, glm::vec3(.25f), box);
    addMedium("Degenerate fog", {0.f, 2.f, 1.f}, {1.f, 1.f, 0.f}, sphere);

    const auto verifyLocalColumn = [&](float globalExtinction) {
        fog.extinction = globalExtinction;
        const auto local = render(SceneFogStatus::Froxel);
        require(local.integratedFogVolume && local.froxelFog.localMediaCount == 2 &&
            local.froxelFog.localTileReferences > 0 && local.froxelFog.localTileReferences < 2u * extent.x * extent.y,
            "fog tile table did not retain the expected visible media or cull offscreen and singular nodes");
        require(maxRgbError(background, readPixels(*local.color)) > .1f, "local fog did not change the surface");
        readColumn(*local.integratedFogVolume);
        const auto boxFromWorld = glm::inverse(boxNode->getTransform().worldMatrix());
        const auto sphereFromWorld = glm::inverse(sphereNode->getTransform().worldMatrix());
        float previous = 0.f;
        float transmittance = 1.f;
        glm::vec3 scatter(0.f);
        float error = 0.f;
        unsigned overlapping = 0;
        for (unsigned i = 0; i < column.size(); ++i) {
            const float boundary = Camera::nearPlane * std::pow(fog.maxDistance / Camera::nearPlane, float(i + 1) / volume.depthSlices);
            // 参考从相机中心射线的世界空间段中点计算盒、球和调制后的消光。
            const glm::vec4 midpoint(0.f, 2.f, 3.f - .5f * (boundary + previous), 1.f);
            const auto boxP = glm::abs(glm::vec3(boxFromWorld * midpoint));
            const auto sphereP = glm::vec3(sphereFromWorld * midpoint);
            const float fromBox = glm::all(glm::lessThanEqual(boxP, glm::vec3(1.f))) ? box.extinction : 0.f;
            const auto wave = glm::sin(6.2831853f * sphere.noiseFrequency * sphereP);
            const float modulation = 1.f - .5f * sphere.noiseStrength * (1.f + wave.x * wave.y * wave.z);
            const float fromSphere = glm::length(sphereP) <= 1.f ? sphere.extinction * modulation : 0.f;
            if (fromBox > 0.f && fromSphere > 0.f) ++overlapping;
            const float extinction = globalExtinction + fromBox + fromSphere;
            const float t = std::exp(-extinction * (boundary - previous));
            if (extinction > 0.f) {
                const auto source = fog.color * globalExtinction + box.scatteringAlbedo * fromBox + sphere.scatteringAlbedo * fromSphere;
                scatter += transmittance * (1.f - t) / extinction * source;
            }
            transmittance *= t;
            error = (std::max)(error, glm::length(column[i] - glm::vec4(scatter, transmittance)));
            previous = boundary;
        }
        std::cout << backend << " local fog with global extinction " << globalExtinction << ": cols/refs="
            << (extent.x * extent.y) << '/' << local.froxelFog.localTileReferences << ", overlap=" << overlapping
            << ", far T=" << column.back().a << ", reference=" << transmittance << ", max error=" << error << '\n';
        require(overlapping > 0 && error < .002f, "local fog column did not match the world-space mixture reference");
    };
    verifyLocalColumn(0.f);
    verifyLocalColumn(.23f);

    const ShaderHandle inject(ShaderLibrary::FroxelFogInjectShaderName(), {"ENGINE_FOG_INJECT"});
    const auto localBefore = readPixels(*render(SceneFogStatus::Froxel).color);
    const auto originalInjection = shaders.getComputePass(inject);
    const auto originalIntegrationWithMedia = shaders.getComputePass(integrate);
    constexpr auto layoutPath = "resources/shaders/froxel_fog_storage.glsl";
    std::ifstream layoutInput(shaderFiles.root / layoutPath, std::ios::binary);
    std::string originalLayout((std::istreambuf_iterator<char>(layoutInput)), {});
    originalLayout.erase(std::remove(originalLayout.begin(), originalLayout.end(), '\r'), originalLayout.end());
    layoutInput.close();
    require(originalInjection && originalIntegrationWithMedia, "could not locate the active local fog programs");
    const auto rejectLayout = [&](const char* name, std::string_view original, std::string_view modified) {
        auto candidate = originalLayout;
        const auto pos = candidate.find(original);
        require(pos != std::string::npos, "could not locate the local fog declaration under test");
        candidate.replace(pos, original.size(), modified);
        shaderFiles.write(layoutPath, candidate);
        shaders.requestReload();
        const auto rejectedColor = readPixels(*render(SceneFogStatus::Froxel).color);
        const float error = maxRgbError(localBefore, rejectedColor);
        const bool retained = shaders.getComputePass(inject) == originalInjection &&
            shaders.getComputePass(integrate) == originalIntegrationWithMedia;
        std::cout << backend << " incompatible local fog " << name << ": RGB error=" << error
            << ", retained both pipelines=" << retained << '\n';
        require(retained && rejectedColor == localBefore, "incompatible local fog storage changed the active compute programs or image");
    };
    rejectLayout("matrix order", "column_major, binding = 3", "row_major, binding = 3");
    rejectLayout("member offsets", "vec4 albedoExtinction;\n    vec4 shapeNoise;", "vec4 shapeNoise;\n    vec4 albedoExtinction;");
    rejectLayout("record stride", "vec4 shapeNoise;", "vec4 shapeNoise;\n    vec4 padding;");
    rejectLayout("tile table start", "uint tileTable[];", "uint padding;\n    uint tileTable[];");
    shaderFiles.write(layoutPath, originalLayout);
    shaders.requestReload();
    require(readPixels(*render(SceneFogStatus::Froxel).color) == localBefore && shaders.getComputePass(inject) != originalInjection &&
        shaders.getComputePass(integrate) != originalIntegrationWithMedia,
        "restoring the local fog layout did not publish compatible compute programs and preserve the image");

    parent->setVisible(false);
    sphereNode->setVisible(false);
    fog.extinction = 0.f;
    const auto hidden = render(SceneFogStatus::Disabled);
    require(!hidden.integratedFogVolume && readPixels(*hidden.color) == background,
        "hierarchy-hidden, offscreen or singular media changed the scene");
}

} // 命名空间 volume_test 结束
