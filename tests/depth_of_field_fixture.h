#pragma once

#include "compute_buffer_fixture.h"
#include "mesh_upload_fixture.h"
#include "shader_include_fixture.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>

namespace compute_test {

template<class Backend>
class DoFTestContext : public Backend {
public:
    void rejectBloomReconstruction(ShaderLibrary& shaders) {
        const auto temporal = shaders.getPassStrict(ShaderHandle(ShaderLibrary::TemporalSceneColorShaderName()), ShaderPassType::Forward);
        const auto upsample = shaders.getPassStrict(ShaderHandle(std::string(ShaderLibrary::PostProcessShaderName()) + "/upsample"),
            ShaderPassType::Forward);
        require(temporal && upsample, "missing temporal color or Bloom upsample program");
        temporalProgram_ = temporal.get();
        upsampleProgram_ = upsample.get();
        temporalColor_ = nullptr;
        afterUpsample_ = false;
        bloomInputRejected_ = false;
    }

    // 池中复用的纹理保留首次分配时的名称。按本帧实际绑定的程序找出时域输出，
    // 只拒绝上采样之后合成阶段对它的读取，不干扰更早的亮部提取。
    bool beginRendering(FrameBufferInfo& target) override {
        if (!Backend::beginRendering(target)) return false;
        if (temporalProgram_)
            currentColor_ = target.colorAttachments.empty() ? nullptr : target.colorAttachments.front().texture;
        return true;
    }

    void bindPipeline(GraphicsPipeline& pipeline) override {
        Backend::bindPipeline(pipeline);
        if (!temporalProgram_) return;
        if (pipeline.shader == temporalProgram_) temporalColor_ = currentColor_;
        afterUpsample_ = pipeline.shader == upsampleProgram_;
    }

    bool bloomInputRejected() const { return bloomInputRejected_; }
    void rejectLensOutput() { rejectLensOutput_ = true; }
    bool lensOutputRejectionPending() const { return rejectLensOutput_; }

    bool transitionTexture(const realtimerenderingengine::Texture2D& texture, realtimerenderingengine::TextureAccess access,
        const realtimerenderingengine::TextureSubresourceRange& range) override {
        using realtimerenderingengine::TextureAccess;
        const auto& name = texture.desc().debugName;
        if (rejectLensOutput_ && access == TextureAccess::ColorAttachment && name.rfind("display/lens:color0", 0) == 0) {
            rejectLensOutput_ = false;
            return false;
        }
        if (afterUpsample_ && access == TextureAccess::ShaderSample && &texture == temporalColor_) {
            temporalProgram_ = upsampleProgram_ = nullptr;
            currentColor_ = temporalColor_ = nullptr;
            afterUpsample_ = false;
            bloomInputRejected_ = true;
            return false;
        }
        return Backend::transitionTexture(texture, access, range);
    }

private:
    // 这些指针仅用于一次录制内的身份比较，着色器由当前夹具的 ShaderLibrary 持有。
    const Shader* temporalProgram_ = nullptr;
    const Shader* upsampleProgram_ = nullptr;
    const Texture2D* currentColor_ = nullptr;
    const Texture2D* temporalColor_ = nullptr;
    bool afterUpsample_ = false;
    bool bloomInputRejected_ = false;
    bool rejectLensOutput_ = false;
};

template<class Context, class BeginFrame, class SubmitFrame, class ReadPixels>
void verifyDepthOfFieldAndLens(Context& context, const char* backend,
    BeginFrame beginFrame, SubmitFrame submitFrame, ReadPixels readPixels) {
    using namespace realtimerenderingengine;
    Scene scene("Near foreground, focus strip, and distant plane");
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    Camera camera;
    const auto panel = [&](Scene& target, const char* name, glm::vec2 position, float depth, glm::vec2 scale, glm::vec3 radiance) {
        MeshAsset quad;
        quad.hasNormals = true;
        for (const auto corner : std::array{glm::vec2(-1.f, -1.f), glm::vec2(1.f, -1.f), glm::vec2(1.f, 1.f), glm::vec2(-1.f, 1.f)}) {
            MeshVertex vertex{};
            vertex.position = {corner.x * scale.x, corner.y * scale.y, 0.f};
            vertex.normal = {0.f, 0.f, 1.f};
            quad.vertices.push_back(vertex);
            quad.localBounds.encapsulate(vertex.position);
        }
        quad.indices = {0, 1, 2, 0, 2, 3};
        auto mat = std::make_shared<MaterialAsset>();
        mat->material.diffuseColor = glm::vec3(0.f);
        mat->material.emissiveColor = radiance;
        auto mesh = Mesh::fromAsset(assets.loadProceduralMesh(name, quad));
        require(mesh != nullptr, "could not upload depth-of-field panel");
        mesh->publishSourceMaterial(mat);
        mesh->castShadows = false;
        auto node = std::make_unique<SceneNode>(name);
        node->getTransform().setLocalPosition({position.x, position.y, -depth});
        node->addMesh(std::move(mesh));
        require(target.attach(std::move(node)), "could not attach depth-of-field panel");
    };
    panel(scene, "dof/near", {-.16f, 0.f}, .2f, {.135f, .09f}, {1.f, .02f, 0.f});
    panel(scene, "dof/focus", {.16f, 0.f}, .9f, {.09f, .22f}, {0.f, .8f, 0.f});
    panel(scene, "dof/far-blue", {-1.1f, 0.f}, 3.f, {1.1f, 1.5f}, {0.f, 0.f, .7f});
    panel(scene, "dof/far-dark", {1.1f, 0.f}, 3.f, {1.1f, 1.5f}, {0.f, 0.f, .02f});

    RenderFrameOptions options;
    options.display.enabled = true;
    options.display.exposure = .8f;
    options.depthOfField.focusMeters = .9f;
    options.depthOfField.fNumber = .6f;
    options.depthOfField.maxRadiusPixels = 24.f;
    options.depthOfField.exportCircleOfConfusion = true;
    glm::ivec2 extent{101, 79};
    renderer.resize(extent.x, extent.y);

    const auto capture = [&](Scene& current, DepthOfFieldStatus expected) {
        beginFrame();
        const auto frame = renderer.renderFrame(current, camera, options);
        submitFrame();
        require(frame.color && frame.displayColor && frame.depthOfField == expected &&
            renderer.getLastRenderGraphStats().failedPassCount == 0, "depth-of-field render result or status was wrong");
        return frame;
    };
    const auto pixelIndex = [&](int x, int y) { return std::size_t(y) * extent.x + x; };
    const auto row = [&] { return extent.y / 2; };
    const auto screenX = [&](float x, float z) {
        const auto view = camera.getView(float(extent.x) / extent.y);
        return static_cast<int>((.5f + .5f * view.projection[0][0] * x / z) * extent.x);
    };
    const auto original = readPixels(*capture(scene, DepthOfFieldStatus::Off).color);
    options.depthOfField.enabled = true;
    const auto active = capture(scene, DepthOfFieldStatus::Applied);
    require(active.circleOfConfusion != nullptr, "did not export the requested CoC");
    const auto filtered = readPixels(*active.color);
    const auto circles = readPixels(*active.circleOfConfusion);
    const auto focusPixel = pixelIndex(screenX(.16f, .9f), row());
    require(std::abs(circles[focusPixel].r) < .004f && std::abs(circles[focusPixel].g - .9f) < .003f &&
        glm::length(original[focusPixel] - filtered[focusPixel]) < .003f, "focus plane was blurred");
    float nearCoverage = 0.f;
    for (int x = 1; x < extent.x - 1; ++x) {
        const auto p = pixelIndex(x, row());
        if (original[p].b > .6f && original[p].r < .01f && circles[p].r > 0.f)
            nearCoverage = (std::max)(nearCoverage, filtered[p].r);
    }
    require(nearCoverage > .05f, "near disc did not cover any neighboring distant pixel");
    // 远层两块等深背板的接缝位于上方，避开近物膨胀与焦平面条带。
    float farMix = 0.f;
    for (int x = extent.x / 2 - 2; x <= extent.x / 2 + 2; ++x) {
        const auto p = pixelIndex(x, extent.y * 7 / 8);
        require(circles[p].r > .5f && original[p].r < .01f, "far edge oracle was covered by other geometry");
        farMix = (std::max)(farMix, std::abs(filtered[p].b - original[p].b));
    }
    require(farMix > .03f, "distant coplanar edge was not gathered by its aperture");
    std::cout << backend << " DoF zero focus radius=" << circles[focusPixel].r << ", near overlap red=" << nearCoverage
        << ", far edge blue change=" << farMix << '\n';

    // 上限保持 20 px，只改变实际弥散圆。前景红色须连续覆盖边缘外的相应长度。
    options.depthOfField.maxRadiusPixels = 20.f;
    int edge = -1;
    for (int x = 0; x < extent.x; ++x) {
        if (original[pixelIndex(x, row())].r > .8f) edge = x;
    }
    require(edge > 0 && edge < extent.x - 10, "near edge reference did not separate both layers");
    int lastCoverage = 0;
    for (const float aperture : {1.39f, .695f}) {
        options.depthOfField.fNumber = aperture;
        const auto spread = capture(scene, DepthOfFieldStatus::Applied);
        const auto colors = readPixels(*spread.color);
        const auto radius = -readPixels(*spread.circleOfConfusion)[pixelIndex(edge - 1, row())].r;
        int continuous = 0;
        for (int x = edge + 1; x < extent.x && colors[pixelIndex(x, row())].r > .08f; ++x) ++continuous;
        require(continuous >= int(std::floor(radius)) - 1 && continuous > lastCoverage,
            "foreground circle had a gap or insufficient coverage at its actual radius");
        lastCoverage = continuous;
        std::cout << backend << " DoF near edge radius/continuous coverage=" << radius << '/' << continuous << '\n';
    }
    extent = {101, 101};
    renderer.resize(extent.x, extent.y);
    options.depthOfField.fNumber = .8874f;
    Scene splitX("Coplanar near panel with a vertical seam");
    Scene splitY("Coplanar near panel with a horizontal seam");
    panel(splitX, "dof/seam-x-red", {-.08f, 0.f}, .2f, {.08f, .16f}, {1.f, 0.f, 0.f});
    panel(splitX, "dof/seam-x-blue", {.08f, 0.f}, .2f, {.08f, .16f}, {0.f, 0.f, 1.f});
    panel(splitY, "dof/seam-y-red", {0.f, -.08f}, .2f, {.16f, .08f}, {1.f, 0.f, 0.f});
    panel(splitY, "dof/seam-y-blue", {0.f, .08f}, .2f, {.16f, .08f}, {0.f, 0.f, 1.f});
    const auto seamProfile = [&](Scene& panels, bool acrossX) {
        options.depthOfField.enabled = false;
        const auto sharp = readPixels(*capture(panels, DepthOfFieldStatus::Off).color);
        options.depthOfField.enabled = true;
        const auto applied = capture(panels, DepthOfFieldStatus::Applied);
        const auto soft = readPixels(*applied.color);
        const auto coc = readPixels(*applied.circleOfConfusion);
        const auto sample = [&](int axial) { return acrossX ? pixelIndex(axial, row()) : pixelIndex(row(), axial); };
        int redEdge = -1, stepInRed = 0;
        for (int axial = row() - 3; axial <= row() + 3 && redEdge < 0; ++axial) {
            if (sharp[sample(axial)].r < .8f) continue;
            if (sharp[sample(axial - 1)].b > .8f) { redEdge = axial; stepInRed = 1; }
            if (sharp[sample(axial + 1)].b > .8f) { redEdge = axial; stepInRed = -1; }
        }
        require(redEdge > 0 && std::abs(coc[sample(redEdge)].r + 8.f) < .15f,
            "two-color near panel did not render an eight-pixel CoC");
        std::array<float, 6> addedBlue{};
        for (int offset = 0; offset < static_cast<int>(addedBlue.size()); ++offset) {
            addedBlue[offset] = soft[sample(redEdge + stepInRed * offset)].b;
        }
        return addedBlue;
    };
    const auto mixedX = seamProfile(splitX, true);
    const auto mixedY = seamProfile(splitY, false);
    float seamError = 0.f;
    for (std::size_t i = 0; i < mixedX.size(); ++i) {
        seamError = (std::max)(seamError, std::abs(mixedX[i] - mixedY[i]));
    }
    // 第三个完整像素已超出全分辨率双线性插值能覆盖的相邻半分辨率格。
    require(mixedX[3] > .08f && mixedY[3] > .08f && seamError < .065f,
        "equal-depth near aperture did not mix the two seam orientations");
    std::cout << backend << " DoF two-axis near seam red-side blue=" << mixedX[3] << '/' << mixedY[3]
        << ", profile delta=" << seamError << '\n';
    extent = {101, 79};
    renderer.resize(extent.x, extent.y);
    options.depthOfField.fNumber = .6f;
    options.depthOfField.maxRadiusPixels = 24.f;
    for (const auto settings : std::array{glm::ivec3{101, 79, 45}, glm::ivec3{201, 157, 45}, glm::ivec3{101, 79, 36}}) {
        extent = {settings.x, settings.y};
        renderer.resize(extent.x, extent.y);
        camera.setVerticalFov(static_cast<float>(settings.z));
        const auto frame = capture(scene, DepthOfFieldStatus::Applied);
        const auto coc = readPixels(*frame.circleOfConfusion);
        const auto nearSample = coc[pixelIndex(screenX(-.042f, .2f), row())];
        const auto farSample = coc[pixelIndex(screenX(0.f, 3.f), row())];
        // 用物理焦距和独立的视野换算参考，记录纵向像素数变化的有符号弥散半径。
        const double sensor = .024;
        const double f = sensor / (2 * std::tan(glm::radians(double(settings.z)) / 2));
        const double ratio = f * f * extent.y / (.9 - f) / (.6 * 2 * sensor);
        require(std::abs(nearSample.r - std::clamp(ratio * (.2 - .9) / .2, -24., 24.)) < .04 &&
            std::abs(farSample.r - std::clamp(ratio * (3. - .9) / 3., -24., 24.)) < .04,
            "circle of confusion did not scale with field of view and output height");
        std::cout << backend << " DoF " << settings.x << 'x' << settings.y << " FOV " << settings.z
            << " near/far radius=" << nearSample.r << '/' << farSample.r << '\n';
    }
    options.sceneSamples = 4;
    beginFrame();
    const auto msaa = renderer.renderFrame(scene, camera, options);
    submitFrame();
    require((context.backend() == RenderBackend::OpenGL ? msaa.sceneSamples > 1 && msaa.sceneDepthResolved :
        msaa.sceneSamples == 1 && msaa.sceneSampleFallback == SceneSampleFallback::DepthOfField) &&
        msaa.displayColor && msaa.depthOfField == DepthOfFieldStatus::Applied && msaa.circleOfConfusion,
        "MSAA preference suppressed depth of field");

    // 低分渲染和视口重建继续使用场景网格速度，弥散圆以显示网格的像素为单位。
    options.sceneSamples = 1;
    options.renderScale = .67f;
    options.upscaler = UpscalerMode::Taau;
    options.exportSceneVelocity = true;
    capture(scene, DepthOfFieldStatus::Applied);
    const auto temporal = capture(scene, DepthOfFieldStatus::Applied);
    require(temporal.appliedUpscaler == UpscalerMode::Taau && temporal.sceneVelocity && temporal.sceneExtent != temporal.displayExtent &&
        temporal.circleOfConfusion && temporal.circleOfConfusion->width() == static_cast<unsigned>(extent.x),
        "depth of field disrupted motion vectors or the low-resolution temporal reconstruction");
    const auto temporalCoc = readPixels(*temporal.circleOfConfusion);
    require(std::abs(temporalCoc[pixelIndex(screenX(.16f, .9f), row())].r) < .004f,
        "stable output and jittered depth did not agree at the focus plane");
    std::cout << backend << " depth of field after TAAU, scene/display=" << temporal.sceneExtent.x
        << 'x' << temporal.sceneExtent.y << '/' << extent.x << 'x' << extent.y << '\n';
    options.bloom.enabled = true;
    options.bloom.intensity = .2f;
    options.exportOpaqueColor = true;
    unsigned edgeSamples = 0;
    for (int i = 0; i < 8 && edgeSamples == 0; ++i) {
        context.rejectBloomReconstruction(assets.getShaderLibrary());
        const auto fallback = capture(scene, DepthOfFieldStatus::Applied);
        require(context.bloomInputRejected() && fallback.appliedUpscaler == UpscalerMode::Taau && fallback.opaqueColor,
            "Bloom reconstruction fault fixture did not retain the actual independent temporal result");
        const auto opaque = readPixels(*fallback.opaqueColor);
        const auto grid = readPixels(*fallback.circleOfConfusion);
        const auto source = [&](float pixelX) {
            const int x = std::clamp(int(std::floor(pixelX)), 0, fallback.sceneExtent.x - 1);
            return opaque[(fallback.sceneExtent.y / 2) * fallback.sceneExtent.x + x].r > .8f;
        };
        for (int x = 2; x < extent.x - 2; ++x) {
            const float raw = (float(x) + .5f) * fallback.sceneExtent.x / extent.x;
            const bool rawNear = source(raw);
            if (rawNear == source(raw + fallback.jitterPixels.x)) continue;
            const float actual = grid[pixelIndex(x, row())].g;
            require((actual < .3f) == rawNear, "Bloom fallback used an offset from a reconstruction it did not sample");
            ++edgeSamples;
        }
        if (edgeSamples)
            std::cout << backend << " DoF Bloom raster fallback, jitter=" << fallback.jitterPixels.x << ", edge probes=" << edgeSamples << '\n';
    }
    require(edgeSamples > 0, "Bloom fallback did not expose a nonzero-jitter edge probe");
    options.bloom.enabled = false;
    options.exportOpaqueColor = false;
    options.renderScale = 1.f;
    options.upscaler = UpscalerMode::Spatial;
    options.exportSceneVelocity = false;

    // 源码仅拒绝调试 MRT 变体，正常景深仍应生成，且不谎报可用的弥散圆纹理。
    shader_test::IncludeSources diagnosticFixture(backend);
    const auto shaderRoot = diagnosticFixture.root / "resources/shaders";
    std::filesystem::create_directories(shaderRoot);
    std::filesystem::copy("resources/shaders", shaderRoot, std::filesystem::copy_options::recursive);
    std::ofstream badDiagnostic(shaderRoot / "post_dof_composite.frag", std::ios::binary | std::ios::app);
    badDiagnostic << "\n#ifdef ENGINE_DOF_COC\n#error DOF_DIAGNOSTIC_TEST\n#endif\n";
    badDiagnostic.close();
    require(static_cast<bool>(badDiagnostic), "could not prepare the DoF diagnostic failure fixture");
    AssetManager diagAssets(context, diagnosticFixture.root.generic_string());
    Renderer diagRenderer(context, diagAssets);
    diagRenderer.resize(extent.x, extent.y);
    beginFrame();
    const auto noDiagnostic = diagRenderer.renderFrame(scene, camera, options);
    submitFrame();
    require(noDiagnostic.displayColor && noDiagnostic.depthOfField == DepthOfFieldStatus::Applied &&
        !noDiagnostic.circleOfConfusion, "unavailable CoC diagnostic blocked regular depth of field");

    constexpr auto depthSource = "resources/shaders/post_dof_depth.glsl";
    constexpr auto compositeSource = "resources/shaders/post_dof_composite.frag";
    const auto readShader = [&](const char* relative) {
        std::ifstream input(relative, std::ios::binary);
        require(static_cast<bool>(input), "could not read source for the DoF reload fixture");
        return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    };
    auto changedDepth = readShader(depthSource);
    const auto expression = changedDepth.find("clamp(lensScale");
    require(expression != std::string::npos, "could not adjust the DoF radius for the reload test");
    changedDepth.insert(expression + 6, ".5 * ");
    diagnosticFixture.write(depthSource, changedDepth);
    const auto composite = readShader(compositeSource);
    diagnosticFixture.write(compositeSource, composite + "\n#error DOF_COMPOSITE_TEST\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(510));
    beginFrame();
    const auto mismatched = diagRenderer.renderFrame(scene, camera, options);
    submitFrame();
    require(mismatched.color && mismatched.displayColor && mismatched.depthOfField == DepthOfFieldStatus::Unavailable &&
        !mismatched.circleOfConfusion, "different depth source revisions were mixed or blocked the normal display");

    diagnosticFixture.write(compositeSource, composite);
    std::this_thread::sleep_for(std::chrono::milliseconds(510));
    beginFrame();
    const auto repaired = diagRenderer.renderFrame(scene, camera, options);
    submitFrame();
    require(repaired.displayColor && repaired.depthOfField == DepthOfFieldStatus::Applied && repaired.circleOfConfusion,
        "compatible depth source did not restore regular DoF and diagnostic");
    const auto repairCoc = readPixels(*repaired.circleOfConfusion);
    const auto repairedFar = repairCoc[pixelIndex(screenX(0.f, 3.f), row())].r;
    require(std::abs(repairedFar - 3.0332f * .5f) < .015f, "repaired shaders did not use the new shared radius formula");
    std::cout << backend << " DoF matched reload far radius=" << repairedFar << '\n';

    Scene lensScene("Display-domain lens reference");
    options.depthOfField.enabled = false;
    options.clearColor = {.5f, .5f, .5f, 1.f};
    auto& lens = options.display.lens;
    const auto plain = capture(lensScene, DepthOfFieldStatus::Off);
    const auto plainColors = readPixels(*plain.displayColor);
    lens.enabled = true;
    const auto neutral = capture(lensScene, DepthOfFieldStatus::Off);
    require(!neutral.displayLensApplied && !neutral.displayLensRemapsCoordinates &&
        plainColors == readPixels(*neutral.displayColor), "neutral lens changed the display");
    lens.vignette = .6f;
    const auto vignette = capture(lensScene, DepthOfFieldStatus::Off);
    const auto vignetteColors = readPixels(*vignette.displayColor);
    const auto center = pixelIndex(extent.x / 2, row());
    const auto corner = pixelIndex(1, 1);
    require(vignette.displayLensApplied && !vignette.displayLensRemapsCoordinates && vignetteColors[center] == plainColors[center] &&
        vignetteColors[corner].r < plainColors[corner].r * .5f, "vignette changed the center or failed to darken the corner");
    lens.grain = .2f;
    const auto sampleLens = [&] {
        const auto frame = capture(lensScene, DepthOfFieldStatus::Off);
        require(frame.displayLensApplied && !frame.displayLensRemapsCoordinates, "grain does not remap the view");
        return readPixels(*frame.displayColor);
    };
    options.time = 0.f;
    const auto grain = sampleLens();
    require(grain != vignetteColors && grain == sampleLens(), "display grain did not respond to strength or was nondeterministic");
    options.time = .1f;
    require(grain != sampleLens(), "display grain did not respond to frame time");
    std::cout << backend << " vignette center/corner=" << vignetteColors[center].r << '/' << vignetteColors[corner].r << '\n';

    const auto checkWarp = [&](float distortion, float chromatic, float zoom) {
        lens.enabled = false;
        const auto source = readPixels(*capture(scene, DepthOfFieldStatus::Off).displayColor);
        lens = {};
        lens.enabled = true;
        lens.distortion = distortion;
        lens.chromaticAberration = chromatic;
        lens.zoom = zoom;
        const auto warped = capture(scene, DepthOfFieldStatus::Off);
        const auto distorted = readPixels(*warped.displayColor);
        require(warped.displayLensApplied && warped.displayLensRemapsCoordinates && source != distorted,
            "inverse warp did not move the reference panels or report remapped coordinates");
        const auto reference = [&](glm::vec2 uv, int component) {
            auto coordinate = glm::clamp(uv * glm::vec2(extent) - .5f, glm::vec2(0.f), glm::vec2(extent - 1));
            const auto first = glm::ivec2(coordinate);
            const auto second = glm::min(first + 1, extent - 1);
            const glm::vec2 fraction = coordinate - glm::vec2(first);
            const auto pixel = [&](int x, int y) { return source[pixelIndex(x, y)][component]; };
            return glm::mix(glm::mix(pixel(first.x, first.y), pixel(second.x, first.y), fraction.x),
                glm::mix(pixel(first.x, second.y), pixel(second.x, second.y), fraction.x), fraction.y);
        };
        const float aspect = float(extent.x) / extent.y;
        const float minimum = -.95f / (3.f * (aspect * aspect + 1.f));
        const glm::vec3 coefficients = glm::max(glm::vec3(distortion) + glm::vec3(chromatic, 0.f, -chromatic), glm::vec3(minimum));
        float warpError = 0.f;
        float channelShift = 0.f;
        float minStep = 1.f;
        for (const int y : {1, row(), extent.y - 2}) {
            glm::vec3 previous(-1.f);
            for (int x = 0; x < extent.x; ++x) {
                const glm::vec2 delta = (glm::vec2(x, y) + .5f) / glm::vec2(extent) - .5f;
                const glm::vec2 radius = delta * glm::vec2(2.f * aspect, 2.f);
                const auto displacement = 1.f + coefficients * glm::dot(radius, radius);
                const auto uv = [&](int channel) { return .5f + delta * (displacement[channel] / zoom); };
                const glm::vec3 expected(reference(uv(0), 0), reference(uv(1), 1), reference(uv(2), 2));
                const glm::vec3 actual(distorted[pixelIndex(x, y)]);
                warpError = (std::max)(warpError, glm::length(expected - actual));
                channelShift = (std::max)(channelShift, std::abs(expected.r - reference(uv(1), 0)));
                const glm::vec3 positions(uv(0).x, uv(1).x, uv(2).x);
                const auto steps = positions - previous;
                if (x) minStep = (std::min)({minStep, steps.r, steps.g, steps.b});
                previous = positions;
            }
        }
        require(warpError < .005f && minStep > 0.f && (chromatic == 0.f || channelShift > .015f),
            "inverse warp did not preserve the monotonic per-channel reference across the full image");
        std::cout << backend << " inverse warp " << extent.x << 'x' << extent.y << ", max error=" << warpError
            << ", min step=" << minStep << ", chromatic shift red=" << channelShift << '\n';
    };
    checkWarp(-.16f, .08f, 1.2f);
    extent = {160, 90};
    renderer.resize(extent.x, extent.y);
    checkWarp(-.25f, 0.f, 1.f);
    checkWarp(0.f, 0.f, 1.4f);
    checkWarp(0.f, .08f, 1.f);

    // 镜头失败应回到未移动的显示候选，此时拾取坐标可以继续使用。
    context.rejectLensOutput();
    beginFrame();
    const auto fallback = renderer.renderFrame(scene, camera, options);
    submitFrame();
    require(!context.lensOutputRejectionPending() && fallback.displayColor && !fallback.displayLensApplied &&
        !fallback.displayLensRemapsCoordinates, "failed lens output changed the fallback display coordinates");
    const auto recovered = capture(scene, DepthOfFieldStatus::Off);
    require(recovered.displayLensRemapsCoordinates, "successful lens output did not recover its remap status");
}

} // 命名空间 compute_test 结束
