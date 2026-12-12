#pragma once

#include "compute_buffer_fixture.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include <array>
#include <cmath>

namespace compute_test {

template<class BeginFrame, class SubmitFrame, class ReadPixel>
void verifyFilmicCurve(RenderContext& context, const char* backend, BeginFrame beginFrame, SubmitFrame submitFrame, ReadPixel readPixel) {
    using namespace realtimerenderingengine;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(13, 11);
    Scene scene("Linear tone curve reference patches");
    const Camera camera;
    RenderFrameOptions options;
    options.display.enabled = true;
    options.display.exposure = 1.0f;
    options.display.filmicWhitePoint = 4.0f;
    const std::array<glm::vec3, 7> patches{glm::vec3(0.f), glm::vec3(.018f), glm::vec3(.18f), glm::vec3(.55f),
        glm::vec3(4.f), glm::vec3(40.f), glm::vec3(.08f, .4f, 2.5f)};
    const auto filmic = [](double x) {
        return (.15 * x * x + .05 * x + .004) / (.15 * x * x + .5 * x + .06) - .02 / .3;
    };
    const auto white = filmic(options.display.filmicWhitePoint);
    float maxError = 0.f;
    for (const auto curve : {ToneCurve::Exponential, ToneCurve::Filmic}) {
        options.display.toneCurve = curve;
        for (const auto patch : patches) {
            options.clearColor = glm::vec4(patch, 1.f);
            beginFrame();
            const auto frame = renderer.renderFrame(scene, camera, options);
            submitFrame();
            require(frame.displayColor && frame.color && renderer.getLastRenderGraphStats().failedPassCount == 0,
                "tone curve did not render through the normal display chain");
            glm::vec3 expected;
            for (int channel = 0; channel < 3; ++channel) {
                const float input = patch[channel];
                // 参考使用直接的双精度多项式展开。白点和超白都必须映射到 1。
                expected[channel] = curve == ToneCurve::Exponential ? 1.f - std::exp(-input) :
                    static_cast<float>(filmic((std::min)(input, options.display.filmicWhitePoint)) / white);
            }
            const auto sampled = readPixel(*frame.displayColor, 6, 5);
            maxError = (std::max)(maxError, glm::length(glm::vec3(sampled) - expected));
            require(maxError < .0015f && sampled.a == 1.f, "display tone curve differs from the linear HDR reference");
        }
    }
    std::cout << backend << " filmic and exponential linear display max RGB error=" << maxError << '\n';
}

} // 命名空间 compute_test 结束
