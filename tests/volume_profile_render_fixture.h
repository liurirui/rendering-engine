#pragma once

#include "compute_buffer_fixture.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Renderer/Volume/VolumeProfile.h>
#include <Engine/Scene/Scene.h>

namespace volume_test {

template<class BeginFrame, class SubmitFrame, class ReadPixel>
void verifyProfileRendering(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, SubmitFrame submitFrame, ReadPixel readPixel) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(23, 17);
    Scene scene("Volume priority and spherical blend");
    Camera camera;
    const float amount = .5f;
    RenderFrameOptions settings;
    settings.clearColor = glm::vec4(amount, amount, amount, 1.f);
    settings.display.enabled = true;
    VolumeProfile global;
    global.name = "Global";
    global.fog.mode = global.exposure.mode = global.lens.mode = global.tone.mode = VolumeOverride::Blend;
    global.fog.settings.analytic.enabled = true;
    global.fog.settings.analytic.color = glm::vec3(amount);
    global.exposure.settings.manual = .4f;
    global.lens.settings.enabled = true;
    global.lens.settings.vignette = .6f;
    global.lens.settings.zoom = 1.2f;
    global.tone.settings.dither = true;

    VolumeProfile local;
    local.name = "Exit";
    local.global = false;
    local.radius = 4.f;
    local.falloff = 2.f;
    local.priority = 5;
    local.exposure.mode = VolumeOverride::Blend;
    local.exposure.settings.manual = 1.2f;
    local.fog.mode = local.lens.mode = local.tone.mode = VolumeOverride::Bypass;
    settings.volumeProfiles = {local, global};
    for (const auto sample : {glm::vec2(5.f, .4f), glm::vec2(3.5f, .525f), glm::vec2(3.f, .8f), glm::vec2(0.f, 1.2f)}) {
        camera.setPosition({sample.x, 0.f, 0.f});
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, settings);
        submitFrame();
        const bool lensActive = sample.x > 3.f;
        require(frame.displayColor && frame.displayLensApplied == lensActive &&
            frame.displayLensRemapsCoordinates == lensActive && frame.presentationDither == lensActive &&
            frame.appliedToneCurve == ToneCurve::Exponential &&
            frame.sceneFog == (lensActive ? SceneFogStatus::Analytic : SceneFogStatus::Disabled),
            "volume fog, lens or dither did not reach the display result");
        const auto actual = readPixel(*frame.displayColor, 11, 8).r;
        const auto expected = 1.f - std::exp(-amount * sample.y);
        require(std::abs(actual - expected) < .001f, "profile blend did not reach the actual tone map");
        std::cout << backend << " volume camera X=" << sample.x << ", red actual/reference=" << actual << '/'
            << expected << ", lens=" << lensActive << '\n';
    }
    require(!settings.display.lens.enabled && !settings.display.dither && settings.display.exposure == DisplayOptions{}.exposure,
        "rendering a profile altered the original host controls");
}

} // 命名空间 volume_test 结束
