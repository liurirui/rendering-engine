#pragma once

#include "luminance_meter_fixture.h"
#include "shader_include_fixture.h"
#include <Engine/Base/Camera.h>
#include <Engine/Renderer/FullscreenQuad.h>
#include <Engine/RHI/Shader.h>
#include <Engine/Assets/AssetManager.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include <iterator>

namespace compute_test {
using realtimerenderingengine::FrameBufferInfo;
using realtimerenderingengine::Texture2D;
using realtimerenderingengine::TextureAccess;
using realtimerenderingengine::TextureSubresourceRange;

enum class ExposureSampleFault { None, Transition, Binding };

template<class Backend>
class ExposureTestContext : public Backend {
public:
    void setExposureFault(ExposureSampleFault fault) { pending_ = fault; }
    unsigned rejectedExposureSamples() const { return rejected_; }
    void rejectNextTemporalDiagnostic() { rejectDiagnostic_ = true; }
    bool rejectedTemporalDiagnostic() const { return rejectedDiagnostic_; }

    bool beginRendering(FrameBufferInfo& framebuffer) override {
        if (rejectDiagnostic_ && !framebuffer.colorAttachments.empty()) {
            const auto* color = framebuffer.colorAttachments.front().texture;
            if (color && color->desc().debugName.rfind("display/temporal-debug", 0) == 0) {
                rejectDiagnostic_ = false;
                rejectedDiagnostic_ = true;
                return false;
            }
        }
        return Backend::beginRendering(framebuffer);
    }

    bool transitionTexture(const Texture2D& texture, TextureAccess access, const TextureSubresourceRange& range) override {
        if (access == TextureAccess::ShaderSample && reject(texture, ExposureSampleFault::Transition)) return false;
        return Backend::transitionTexture(texture, access, range);
    }

    bool bindPassTexture2D(std::uint32_t slot, const Texture2D& texture) override {
        if (slot == 1 && reject(texture, ExposureSampleFault::Binding)) return false;
        return Backend::bindPassTexture2D(slot, texture);
    }

private:
    bool reject(const Texture2D& texture, ExposureSampleFault requested) {
        if (pending_ != requested || texture.desc().debugName.rfind("display/exposure-state-", 0) != 0) return false;
        pending_ = ExposureSampleFault::None;
        ++rejected_;
        return true;
    }

    ExposureSampleFault pending_ = ExposureSampleFault::None;
    unsigned rejected_ = 0;
    bool rejectDiagnostic_ = false;
    bool rejectedDiagnostic_ = false;
};

template<class Context, class BeginFrame, class SubmitFrame, class ReadPixel>
void verifyAutoExposure(Context& context, const char* backend,
    bool expectsHistogram, BeginFrame beginFrame, SubmitFrame submitFrame, ReadPixel readPixel) {
    using namespace realtimerenderingengine;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(17, 13);
    Scene scene("Exposure transition between indoor and outdoor luminance");
    const Camera camera;
    const float indoor = std::exp2(-5.75f);
    const float outdoor = std::exp2(.25f);
    const float indoorEv = std::log2(LuminanceMeter::middleGray / indoor);
    const float outdoorEv = std::log2(LuminanceMeter::middleGray / outdoor);
    RenderFrameOptions options;
    options.display.enabled = true;
    options.display.autoExposure.enabled = true;
    options.display.exportExposureState = true;
    options.display.autoExposure.brightenSeconds = 1.3f;
    options.display.autoExposure.darkenSeconds = .33f;
    const auto expectedPath = expectsHistogram ? ExposureStatus::HistogramState : ExposureStatus::RasterState;
    const auto render = [&](float luminance, float time, ExposureStatus expected) {
        options.time = time;
        options.clearColor = glm::vec4(luminance, luminance, luminance, 1.f);
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        submitFrame();
        require(frame.color && frame.displayColor && frame.exposure == expected &&
            static_cast<bool>(frame.exposureState) == (expected != ExposureStatus::Manual) &&
            renderer.getLastRenderGraphStats().failedPassCount == 0, "normal Renderer did not publish the expected exposure");
        return frame;
    };
    const auto check = [&](const RenderedFrame& frame, float sceneLuminance, float expectedEv, float targetEv, float meanLog) {
        require(frame.exposureState->width() == 1 && frame.exposureState->height() == 1, "exposure state was not one pixel");
        const auto state = readPixel(*frame.exposureState, 0, 0);
        const auto display = readPixel(*frame.displayColor, 8, 6);
        require(std::abs(std::log2(state.r) - expectedEv) < .001f && std::abs(state.g - targetEv) < .001f &&
            std::abs(state.b - meanLog) < .001f && state.a == 1.f, "view exposure stopped at the wrong EV or measured a post effect");
        require(std::abs(display.r - (1.f - std::exp(-sceneLuminance * state.r))) < .001f,
            "tone mapping did not consume its actual automatic exposure");
        return std::log2(state.r);
    };
    const float expectedOutdoor = glm::mix(indoorEv, outdoorEv,
        1.f - std::exp(-1.f / options.display.autoExposure.darkenSeconds));
    const float expectedIndoor = glm::mix(expectedOutdoor, indoorEv,
        1.f - std::exp(-1.f / options.display.autoExposure.brightenSeconds));
    for (const std::uint64_t fps : {30u, 60u, 120u}) {
        options.viewId = {fps, 1};
        check(render(indoor, 0.f, expectedPath), indoor, indoorEv, indoorEv, -5.75f);
        RenderedFrame output;
        for (std::uint64_t frame = 1; frame <= fps; ++frame) output = render(outdoor, float(frame) / float(fps), expectedPath);
        const float bright = check(output, outdoor, expectedOutdoor, outdoorEv, .25f);
        for (std::uint64_t frame = 1; frame <= fps; ++frame) output = render(indoor, 1.f + float(frame) / float(fps), expectedPath);
        const float dark = check(output, indoor, expectedIndoor, indoorEv, -5.75f);
        std::cout << backend << " auto exposure " << fps << " FPS, bright/dark EV=" << bright << '/' << dark
            << ", CPU=" << expectedOutdoor << '/' << expectedIndoor << '\n';
        renderer.releaseViewHistory(options.viewId);
    }

    // 宿主可不提供时域场景键，显式视口仍各自拥有曝光适应。
    const RenderFrameInput hostInput;
    const auto hostFrame = [&](RenderViewId view, float luminance, float time) {
        options.viewId = view;
        options.time = time;
        options.clearColor = glm::vec4(luminance, luminance, luminance, 1.f);
        beginFrame();
        const auto frame = renderer.renderFrame(hostInput, camera, options);
        submitFrame();
        require(frame.color && frame.displayColor && frame.exposure == expectedPath && frame.exposureState,
            "host HDR view did not publish its automatic exposure");
        return frame;
    };
    const RenderViewId hostA{110, 1}, hostB{111, 1};
    check(hostFrame(hostA, indoor, 0.f), indoor, indoorEv, indoorEv, -5.75f);
    check(hostFrame(hostB, outdoor, 0.f), outdoor, outdoorEv, outdoorEv, .25f);
    check(hostFrame(hostA, outdoor, 1.f), outdoor, expectedOutdoor, outdoorEv, .25f);
    const float hostDarkEv = glm::mix(outdoorEv, indoorEv,
        1.f - std::exp(-1.f / options.display.autoExposure.brightenSeconds));
    check(hostFrame(hostB, indoor, 1.f), indoor, hostDarkEv, indoorEv, -5.75f);
    renderer.releaseViewHistory(hostA);
    renderer.releaseViewHistory(hostB);

    options.viewId = {102, 3};
    options.display.autoExposure.exposureEv = {-.5f, .5f};
    options.resetMotionHistory = true;
    check(render(indoor, 0.f, expectedPath), indoor, .5f, .5f, -5.75f);
    options.resetMotionHistory = false;
    options.viewId = {102, 4};
    check(render(outdoor, 0.f, expectedPath), outdoor, -.5f, -.5f, .25f);
    renderer.releaseViewHistory({102, 3});
    options.resetMotionHistory = true;
    check(render(indoor, 0.f, expectedPath), indoor, .5f, .5f, -5.75f);
    options.resetMotionHistory = false;

    options.display.autoExposure.enabled = false;
    options.display.exposure = .4f;
    const auto manual = render(outdoor, 1.f, ExposureStatus::Manual);
    const auto pixel = readPixel(*manual.displayColor, 8, 6);
    require(std::abs(pixel.r - (1.f - std::exp(-outdoor * .4f))) < .001f,
        "turning off automatic exposure did not restore the fixed display exposure");

    // 使用从未编译过适应程序的库。故意缺少该着色器，验证真失败时仍显示固定曝光。
    shader_test::IncludeSources sources(backend);
    const auto shaderRoot = sources.root / "resources/shaders";
    std::filesystem::create_directories(shaderRoot);
    std::filesystem::copy("resources/shaders", shaderRoot, std::filesystem::copy_options::recursive);
    require(std::filesystem::remove(shaderRoot / "exposure_adapt.frag"), "exposure fault fixture shader was missing");
    AssetManager fallbackAssets(context, sources.root.generic_string());
    Renderer fallbackRenderer(context, fallbackAssets);
    fallbackRenderer.resize(17, 13);
    options.display.autoExposure.enabled = true;
    beginFrame();
    const auto fallback = fallbackRenderer.renderFrame(scene, camera, options);
    submitFrame();
    require(fallback.color && fallback.displayColor && fallback.exposure == ExposureStatus::Unavailable && !fallback.exposureState &&
        std::abs(readPixel(*fallback.displayColor, 8, 6).r - pixel.r) < .0002f,
        "missing automatic exposure program did not fall back to the same fixed display exposure");
    std::cout << backend << " auto exposure manual fallback red=" << pixel.r << '\n';

    // 宿主在 Renderer 前设置槽 1，在 Renderer 后绘制，不再次绑定该槽。
    const glm::vec4 hostSample(.125f, .5f, .75f, 1.f);
    TextureDesc hostDesc;
    hostDesc.debugName = "host HUD simulation";
    hostDesc.width = hostDesc.height = 1;
    hostDesc.format = TextureFormat::RGBA32_Float;
    hostDesc.usage = TextureUsage::Sampled;
    const TextureUpload2D upload{&hostSample, sizeof(hostSample)};
    const auto hostTexture = context.createTexture(hostDesc, &upload);
    RenderTargetDesc hostTargetDesc;
    hostTargetDesc.debugName = "host HUD output";
    hostTargetDesc.colors.emplace_back();
    RenderTarget hostTarget(context, hostTargetDesc);
    const auto quad = createFullscreenQuad(context);
    constexpr auto hostVertex = R"GLSL(#version 420 core
layout(location = 0) in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); }
)GLSL";
    constexpr auto hostFragment = R"GLSL(#version 420 core
layout(location = 0) out vec4 color;
uniform sampler2D hostColor;
void main() { color = texelFetch(hostColor, ivec2(0), 0); }
)GLSL";
    const auto hostShader = assets.getShaderLibrary().registerShader("tests/exposure/host-hud", hostVertex, hostFragment);
    require(hostTexture && hostTarget.isValid() && quad && hostShader, "could not prepare host HUD sampler");

    options.display.autoExposure.exposureEv = {-12.f, -11.f};
    options.display.exposure = .00001f;
    options.resetMotionHistory = true;
    options.clearColor = {100.f, 100.f, 100.f, 1.f};
    for (auto fault : {ExposureSampleFault::None, ExposureSampleFault::Transition, ExposureSampleFault::Binding, ExposureSampleFault::None}) {
        const bool useExposure = fault == ExposureSampleFault::None;
        context.setExposureFault(fault);
        beginFrame();
        require(context.transitionTexture(*hostTexture, TextureAccess::ShaderSample, {}), "could not ready the host texture");
        context.bindTexture2D(1, hostTexture.get());
        const auto frame = renderer.renderFrame(scene, camera, options);
        require(context.beginRendering(hostTarget.framebuffer()), "could not begin the host HUD stage");
        GraphicsPipeline pipeline;
        pipeline.shader = hostShader.get();
        pipeline.rasterizationState.cullMode = CullMode::None;
        context.setDepthStencilState({false, false});
        context.bindPipeline(pipeline);
        hostShader->setInt("hostColor", 1);
        context.draw(*quad, 0, 6);
        context.endRendering();
        submitFrame();

        const float expected = 1.f - std::exp(-100.f * (useExposure ? std::exp2(-11.f) : .001f));
        require(frame.color && frame.displayColor && frame.exposure == (useExposure ? expectedPath : ExposureStatus::Unavailable) &&
            (frame.exposureState != nullptr) == useExposure &&
            std::abs(readPixel(*frame.displayColor, 8, 6).r - expected) < .0004f,
            "automatic low EV or its real manual fallback did not reach the tone-map output");
        require(readPixel(*hostTarget.colorTexture(), 0, 0) == hostSample,
            "tone mapping did not restore the host texture binding");
        std::cout << backend << " auto exposure low EV and HUD, fault=" << static_cast<int>(fault)
            << ", display=" << readPixel(*frame.displayColor, 8, 6).r << '/' << expected << '\n';
    }
    require(context.rejectedExposureSamples() == 2, "exposure fallback test did not exercise both sampling faults");

    // 诊断画面覆盖常规色调映射。诊断绘制失败时，常规候选和状态仍可读。
    options.upscaler = UpscalerMode::NativeTaa;
    options.temporalDebug = TemporalDebugView::Jitter;
    beginFrame();
    const auto diagnostic = renderer.renderFrame(scene, camera, options);
    submitFrame();
    require(diagnostic.displayColor && diagnostic.displayColor->desc().debugName.rfind("display/temporal-debug", 0) == 0 &&
        diagnostic.exposure == ExposureStatus::DisplayDiagnostic && !diagnostic.exposureState,
        "overriding temporal diagnostic reported the regular tone-map exposure");
    context.rejectNextTemporalDiagnostic();
    beginFrame();
    const auto regular = renderer.renderFrame(scene, camera, options);
    submitFrame();
    require(context.rejectedTemporalDiagnostic() && regular.displayColor && regular.exposure == expectedPath &&
        regular.exposureState && readPixel(*regular.exposureState, 0, 0).a == 1.f &&
        std::abs(readPixel(*regular.displayColor, 8, 6).r - (1.f - std::exp(-100.f * std::exp2(-11.f)))) < .0004f,
        "failed diagnostic did not restore regular display exposure and output");
    std::cout << backend << " auto exposure temporal diagnostic, regular fallback red="
        << readPixel(*regular.displayColor, 8, 6).r << '\n';

    // 测光管线仍在 GPU 上执行，仅使其最后一级写入无效标记。
    std::filesystem::copy_file("resources/shaders/exposure_adapt.frag", shaderRoot / "exposure_adapt.frag");
    const auto invalidateMeasurement = [&](const char* path, std::string_view validFlag) {
        std::ifstream input(sources.root / path, std::ios::binary);
        std::string source((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        input.close();
        const auto flag = source.find(validFlag);
        require(flag != std::string::npos, "could not find the measurement validity flag");
        source.replace(flag, validFlag.size(), "0.0");
        sources.write(path, source);
    };
    invalidateMeasurement("resources/shaders/luminance_histogram_reduce.comp", "kept > 0.0 ? 1.0 : 0.0");
    invalidateMeasurement("resources/shaders/luminance_raster_reduce.frag", "sumAndCount.y > 0.0 ? 1.0 : 0.0");
    AssetManager invalidAssets(context, sources.root.generic_string());
    Renderer invalidRenderer(context, invalidAssets);
    invalidRenderer.resize(17, 13);
    options.upscaler = UpscalerMode::Spatial;
    options.temporalDebug = TemporalDebugView::Off;
    options.clearColor = {outdoor, outdoor, outdoor, 1.f};
    options.display.exposure = .4f;
    beginFrame();
    const auto invalid = invalidRenderer.renderFrame(scene, camera, options);
    submitFrame();
    require(invalid.displayColor && invalid.exposure == expectedPath && invalid.exposureState &&
        invalidRenderer.getLastRenderGraphStats().failedPassCount == 0,
        "invalid measurement did not retain the successfully sampled exposure state route");
    const auto invalidState = readPixel(*invalid.exposureState, 0, 0);
    const float invalidDisplay = readPixel(*invalid.displayColor, 8, 6).r;
    require(invalidState.r == options.display.exposure && invalidState.a == 0.f &&
        std::abs(invalidDisplay - (1.f - std::exp(-outdoor * invalidState.r))) < .001f,
        "invalid GPU measurement did not publish and display the exact fixed gain");
    std::cout << backend << " auto exposure invalid measurement, gain/validity=" << invalidState.r << '/' << invalidState.a
        << ", display=" << invalidDisplay << '\n';
}

} // 命名空间 compute_test 结束
