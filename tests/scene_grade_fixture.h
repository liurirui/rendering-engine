#pragma once

#include "shader_include_fixture.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include <array>
#include <cmath>
#include <iterator>

namespace compute_test {

template<class BeginFrame, class SubmitFrame, class ReadPixel>
void verifySceneGrade(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, SubmitFrame submitFrame, ReadPixel readPixel) {
    using namespace realtimerenderingengine;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(17, 13);
    Scene scene("Scene grade color patches");
    const Camera camera;
    RenderFrameOptions options;
    options.display.enabled = true;
    options.display.exposure = .7f;
    auto& grade = options.display.grade;
    const auto render = [&](Renderer& target, glm::vec3 color, SceneGradeStatus status) {
        options.clearColor = glm::vec4(color, 1.f);
        beginFrame();
        const auto frame = target.renderFrame(scene, camera, options);
        submitFrame();
        require(frame.displayColor && frame.sceneGrade == status, "normal renderer applied an unexpected grade route");
        const glm::vec4 pixel = readPixel(*frame.displayColor, 8, 6);
        require(pixel.a == 1.f, "scene grade changed output alpha");
        return glm::vec3(pixel);
    };
    const auto maxError = [](glm::vec3 actual, glm::vec3 expected) {
        const auto error = glm::abs(actual - expected);
        return (std::max)({error.r, error.g, error.b});
    };
    const auto tone = [&](glm::vec3 rgb) { return glm::vec3(1.f) - glm::exp(-rgb * options.display.exposure); };
    const auto reference = [&](glm::vec3 input) {
        constexpr float middleGray = .18f;
        const glm::vec3 contrasted = middleGray * glm::pow(input * grade.whiteBalance / middleGray, glm::vec3(grade.contrast));
        const float y = glm::dot(contrasted, glm::vec3(.2126f, .7152f, .0722f));
        const float dark = 1.f - glm::smoothstep(.01f, middleGray, y);
        const float bright = glm::smoothstep(middleGray, 1.f, y);
        return tone(contrasted * glm::exp2(grade.shadows * dark + grade.midtones * (1.f - dark - bright) + grade.highlights * bright));
    };
    const auto native = context.computeCapabilities() && context.supportsStorageImageFormat(TextureFormat::RGBA16_Float, TextureKind::ThreeD)
        ? SceneGradeStatus::Volume : SceneGradeStatus::Atlas;
    const std::array patches{glm::vec3(.007f), glm::vec3(.18f), glm::vec3(.8f), glm::vec3(3.f),
        glm::vec3(.02f, .08f, .38f), glm::vec3(1.6f, .32f, .19f), glm::vec3(.28f, 3.6f, .7f)};
    require(maxError(render(renderer, patches.back(), SceneGradeStatus::Off), tone(patches.back())) < .001f,
        "disabled grade did not preserve the original tone map");
    grade.enabled = true;
    for (const auto patch : patches) {
        const auto neutral = render(renderer, patch, native);
        require(maxError(neutral, tone(patch)) < .004f, "neutral shaper LUT changed a patch");
        if (patch.r == patch.g && patch.g == patch.b)
            require(neutral.r == neutral.g && neutral.g == neutral.b, "neutral LUT bent the gray axis");
    }

    grade.whiteBalance = {1.16f, .9f, 1.05f};
    grade.contrast = 1.2f;
    grade.shadows = {.12f, .0f, -.15f};
    grade.midtones = {-.12f, .1f, .0f};
    grade.highlights = {.05f, -.04f, .1f};
    std::array<glm::vec3, patches.size()> nativePixels;
    float maxReferenceError = 0.f;
    unsigned coldPasses = 0;
    unsigned warmPasses = 0;
    for (std::size_t i = 0; i < patches.size(); ++i) {
        nativePixels[i] = render(renderer, patches[i], native);
        maxReferenceError = (std::max)(maxReferenceError, maxError(nativePixels[i], reference(patches[i])));
        if (i == 0) coldPasses = static_cast<unsigned>(renderer.getLastRenderGraphStats().passCount);
        if (i == 1) warmPasses = static_cast<unsigned>(renderer.getLastRenderGraphStats().passCount);
    }
    require(maxReferenceError < .024f, "grade differs from the white balance, contrast and color wheel reference");
    require(coldPasses == warmPasses + (native == SceneGradeStatus::Volume ? 2 : 1), "unchanged scene grade was baked again");

    float atlasDelta = 0.f;
    if (native == SceneGradeStatus::Volume) {
        // 隔离着色器库缺少复制阶段时，仍实际使用同一组参数烘焙的图集。
        shader_test::IncludeSources files(backend);
        const auto root = files.root / "resources/shaders";
        std::filesystem::create_directories(root);
        std::filesystem::copy("resources/shaders", root, std::filesystem::copy_options::recursive);
        require(std::filesystem::remove(root / "scene_grade_copy.comp"), "missing copy shader fixture was incomplete");
        AssetManager atlasAssets(context, files.root.generic_string());
        Renderer raster(context, atlasAssets);
        raster.resize(17, 13);
        for (std::size_t i = 0; i < patches.size(); ++i) {
            const auto actual = render(raster, patches[i], SceneGradeStatus::Atlas);
            atlasDelta = (std::max)(atlasDelta, maxError(actual, nativePixels[i]));
        }
        require(atlasDelta < .002f, "3D and atlas LUT gave different colors");
    }
    // 对比下限的近黑点比原对数 shaper 的首段更暗，验证实际读回对 CPU 曲线的误差。
    grade = {};
    grade.enabled = true;
    grade.contrast = .25f;
    float nearBlackError = 0.f;
    for (float gray : {.0001f, .001f, .01f, .02f, .04f}) {
        const glm::vec3 patch(gray);
        const auto actual = render(renderer, patch, native);
        nearBlackError = (std::max)(nearBlackError, maxError(actual, reference(patch)));
        require(actual.r == actual.g && actual.g == actual.b, "low-contrast LUT bent the gray axis");
    }
    require(nearBlackError < .006f, "near-black contrast left the supported color grade precision");
    std::cout << backend << " scene grade near-black max error=" << nearBlackError << '\n';

    shader_test::IncludeSources reload(backend);
    constexpr auto bakeFile = "resources/shaders/scene_grade_bake.frag";
    constexpr auto toneFile = "resources/shaders/display_tonemap_grade.frag";
    constexpr auto contractFile = "resources/shaders/scene_grade_shaper.glsl";
    const auto reloadRoot = reload.root / "resources/shaders";
    std::filesystem::create_directories(reloadRoot);
    std::filesystem::copy("resources/shaders", reloadRoot, std::filesystem::copy_options::recursive);
    const auto shaderSource = [&](const char* path) {
        std::ifstream input(reload.root / path, std::ios::binary);
        require(static_cast<bool>(input), "could not read an isolated grade shader");
        return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    };
    const auto replace = [](std::string source, std::string_view before, std::string_view after) {
        const auto index = source.find(before);
        require(index != std::string::npos, "could not find the grade reload fixture edit");
        source.replace(index, before.size(), after);
        return source;
    };
    AssetManager reloadAssets(context, reload.root.generic_string());
    Renderer reloading(context, reloadAssets);
    reloading.resize(17, 13);
    auto& programs = reloadAssets.getShaderLibrary();
    const auto poll = [] { std::this_thread::sleep_for(std::chrono::milliseconds(510)); };
    const auto bake = shaderSource(bakeFile);
    const auto tonemap = shaderSource(toneFile);
    const auto shaper = shaderSource(contractFile);
    grade.contrast = 1.f;
    const glm::vec3 reloadPatch(.5f);
    const auto before = render(reloading, reloadPatch, native);
    render(reloading, reloadPatch, native);
    const auto cached = reloading.getLastRenderGraphStats().passCount;
    reload.write(bakeFile, replace(bake, "gradeEncode(rgb * exp2(stops))", "gradeEncode(2.0 * rgb * exp2(stops))"));
    poll();
    const auto refreshed = render(reloading, reloadPatch, native);
    require(maxError(refreshed, tone(reloadPatch * 2.f)) < .006f && refreshed.r > before.r + .2f &&
        reloading.getLastRenderGraphStats().passCount == cached + (native == SceneGradeStatus::Volume ? 2 : 1),
        "successfully reloaded bake shader reused old grade knots");
    const auto oldErrors = programs.getStats().failedReloads;
    reload.write(bakeFile, bake + "\n#error GRADE_BAKE_TEST\n");
    poll();
    const auto unchanged = render(reloading, reloadPatch, native);
    require(unchanged == refreshed && programs.getStats().failedReloads > oldErrors &&
        reloading.getLastRenderGraphStats().passCount == cached, "failed bake reload discarded the active LUT");

    // 让旧色调变体继续存活，烘焙则成功读取新 shaper。两者不可配对。
    reload.write(bakeFile, bake);
    reload.write(contractFile, replace(shaper, "gradeShaperScale = 4.0", "gradeShaperScale = 1.0"));
    reload.write(toneFile, tonemap + "\n#if defined(ENGINE_GRADE_VOLUME) || defined(ENGINE_GRADE_ATLAS)\n"
        "#error GRADE_SHAPER_PAIR_TEST\n#endif\n");
    grade.contrast = 1.5f;
    grade.shadows = grade.midtones = grade.highlights = glm::vec3(1.f);
    poll();
    const auto mismatched = render(reloading, reloadPatch, SceneGradeStatus::Unavailable);
    require(maxError(mismatched, tone(reloadPatch)) < .002f, "mixed shaper revision changed the plain fallback color");
    reload.write(toneFile, tonemap);
    poll();
    const auto repaired = render(reloading, reloadPatch, native);
    require(maxError(repaired, reference(reloadPatch)) < .02f && repaired.r > mismatched.r + .25f,
        "same-generation grade programs did not recover together");
    std::cout << backend << " scene grade reload red warm/success/failure/mismatch/repaired=" << before.r
        << '/' << refreshed.r << '/' << unchanged.r << '/' << mismatched.r << '/' << repaired.r << '\n';

    // 冷启动缺少 shaper 时，普通色调程序不依赖调色 include，仍可独立构建。
    require(std::filesystem::remove(reload.root / contractFile), "missing grade shaper fixture was incomplete");
    AssetManager noGradeAssets(context, reload.root.generic_string());
    Renderer noGrade(context, noGradeAssets);
    noGrade.resize(17, 13);
    require(maxError(render(noGrade, reloadPatch, SceneGradeStatus::Unavailable), tone(reloadPatch)) < .002f,
        "missing shaper blocked the first plain tone-map shader");

    options.display.autoExposure.enabled = true;
    options.display.exportExposureState = true;
    options.resetMotionHistory = true;
    options.clearColor = glm::vec4(patches[1], 1.f);
    beginFrame();
    const auto combined = renderer.renderFrame(scene, camera, options);
    submitFrame();
    require(combined.displayColor && combined.exposureState && combined.sceneGrade == native &&
        readPixel(*combined.exposureState, 0, 0).a == 1.f, "grade disabled the GPU exposure binding");
    std::cout << backend << " scene grade reference error=" << maxReferenceError << ", 3D/atlas delta=" << atlasDelta
        << ", cold/warm passes=" << coldPasses << '/' << warmPasses << '\n';
}

} // 命名空间 compute_test 结束
