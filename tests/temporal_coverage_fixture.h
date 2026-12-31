#pragma once

#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Assets/ShaderLibrary.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include "../src/Example/ViewerScene.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace realtimerenderingengine {

template<class AddPlane, class Read>
void verifyTemporalEdges(Renderer& renderer, Scene& scene, Camera& camera, SceneNode& occluder, AddPlane plane, Read read) {
    const auto check = [](bool ok, const char* reason) {
        if (!ok) throw std::runtime_error(reason);
    };
    RenderFrameOptions options;
    options.bloom.enabled = false;
    const auto draw = [&] {
        auto frame = renderer.renderFrame(scene, camera, options);
        check(frame.appliedUpscaler == options.upscaler && frame.currentSceneHistory &&
            frame.temporalResolvedHistory && frame.temporalFeedback, "missing temporal edge frame");
        return frame;
    };

    // 把亮板右边界放在奇数尺寸的中心。相机不动，抖动仍会在板和背景间切换。
    // 以当前帧重建的八相位均值为参考，既检查稳定性，也避免靠抹去边缘来通过。
    auto& light = occluder.getMeshes().front()->effectiveMaterialAsset()->material.emissiveColor;
    light = glm::vec3(2.5f);
    constexpr int center = 30 * 97 + 48;
    options.display.enabled = true;
    options.temporalDebug = TemporalDebugView::Rejection;
    for (bool upscale : {false, true}) {
        options.upscaler = upscale ? UpscalerMode::Taau : UpscalerMode::NativeTaa;
        options.renderScale = upscale ? .67f : 1.f;
        occluder.getTransform().setLocalPosition({-.19f, 0, 0});
        renderer.releaseViewHistory(options.viewId);
        float minCurrent = 10.f, maxCurrent = 0.f, minResolved = 10.f, maxResolved = 0.f;
        float meanCurrent = 0.f, meanResolved = 0.f;
        std::vector<glm::vec4> firstResolved;
        float fullSwing = 0.f;
        int nearCount = 0, accepted = 0;
        for (int i = 0; i < 24; ++i) {
            const auto frame = draw();
            if (i < 16) continue;
            const auto raw = read(frame.currentSceneHistory)[center];
            const auto image = read(frame.temporalResolvedHistory);
            const auto result = image[center];
            if (firstResolved.empty()) firstResolved = image;
            check(image.size() == firstResolved.size(), "temporal window size changed");
            // 逐像素检查所有相位。仅降低峰值仍可能留下整幅周期抖动，深度则允许逐相位变化。
            for (size_t p = 0; p < image.size(); ++p) {
                const float delta = glm::length(glm::vec3(image[p] - firstResolved[p]));
                check(std::isfinite(delta), "nonfinite temporal output");
                fullSwing = (std::max)(delta, fullSwing);
            }
            const auto state = read(frame.temporalFeedback)[center];
            nearCount += raw.a < 3.f;
            accepted += state.r > .75f;
            if (state.r > 0.f && raw.a > 3.f) {
                check(frame.displayColor && glm::vec3(read(frame.displayColor)[center]) == glm::vec3(0, 1, 0),
                    "accepted coverage shown as rejected");
            }
            check(result.a == raw.a, "temporal edge averaged geometric depth");
            minCurrent = (std::min)(minCurrent, raw.r);
            maxCurrent = (std::max)(maxCurrent, raw.r);
            minResolved = (std::min)(minResolved, result.r);
            maxResolved = (std::max)(maxResolved, result.r);
            meanCurrent += raw.r / 8.f;
            meanResolved += result.r / 8.f;
        }
        std::cout << "Static edge scale=" << options.renderScale << " near=" << nearCount << " accepted=" << accepted
            << " swing=" << maxCurrent - minCurrent << " -> " << maxResolved - minResolved
            << " mean=" << meanCurrent << " -> " << meanResolved << " fullSwing=" << fullSwing << std::endl;
        check(fullSwing < .001f && std::abs(meanResolved - 1.5f) < .002f, "stationary jitter cycle did not converge");
        check(nearCount > 0 && nearCount < 8 && maxCurrent - minCurrent > 1.f,
            "temporal edge did not alternate between surfaces");
        check(accepted == 8 && maxResolved - minResolved < .25f * (maxCurrent - minCurrent) &&
            std::abs(meanCurrent - meanResolved) < .1f, "static temporal edge lost coverage history");

        // 16 帧累计移动 0.008 个显示像素，未越过最近的抖动采样点。
        // 此时中心的真实辐亮度变化不超过 2 × 0.008，不能因相机矩阵改变而重启整个窗口。
        const auto beforeMove = camera.position();
        const float pixelSize = 2.f * 2.6f * std::tan(.5f * glm::radians(camera.verticalFov())) / 61.f;
        float drift = 0.f;
        for (int i = 1; i <= 16; ++i) {
            camera.setPosition(beforeMove + glm::vec3(i * .0005f * pixelSize, 0.f, 0.f));
            const auto frame = draw();
            const auto output = read(frame.temporalResolvedHistory)[center];
            drift = (std::max)(drift, std::abs(output.r - meanResolved));
            check(output.a == read(frame.currentSceneHistory)[center].a, "slow motion averaged geometric depth");
        }
        std::cout << "Subpixel pan scale=" << options.renderScale << " peak=" << drift << std::endl;
        check(drift < .02f, "subpixel camera motion restarted a converged edge");

        // 亮板移走后原位置必须立即恢复背景，不能把真实的解除遮挡当作采样变化。
        occluder.getTransform().setLocalPosition({-1.f, 0, 0});
        camera.setPosition(beforeMove);
        const auto revealed = draw();
        check(std::abs(read(revealed.temporalResolvedHistory)[center].r - .5f) < .002f,
            "moving occluder left a temporal edge ghost");
    }

    options.temporalDebug = TemporalDebugView::Off;
    options.display.enabled = false;

    // 右邻仍有同深度亮板，仅靠邻域中存在同一层无法判定原来那块板是否移走。
    options.upscaler = UpscalerMode::NativeTaa;
    options.renderScale = 1.f;
    const float pixelWidth = 2.f * 2.6f * std::tan(.5f * glm::radians(camera.verticalFov())) / 61.f;
    // 沿扫描线积分亮板覆盖率，再扣除相机平移造成的真实位移，剩余量就是边缘位置误差。
    const auto start = camera.position();
    occluder.getTransform().setLocalPosition({-.19f, 0, 0});
    const auto measurePan = [&](float speed) {
        renderer.releaseViewHistory(options.viewId);
        float currentError = 0.f, resolvedError = 0.f, bias = 0.f;
        int accepted = 0;
        for (int i = 0; i < 32; ++i) {
            const float shift = (i - 16) * speed;
            camera.setPosition(start - glm::vec3(shift * pixelWidth, 0, 0));
            const auto frame = draw();
            if (i < 8) continue;
            const int x = int(std::round(shift));
            const auto error = [&](const Texture2D* texture) {
                const auto row = read(texture);
                float covered = 0.f;
                for (int j = -3; j <= 3; ++j)
                    covered += (row[center + x + j].r - .5f) / 2.f;
                return covered - (3.5f + shift - float(x));
            };
            const float raw = error(frame.currentSceneHistory);
            const float out = error(frame.temporalResolvedHistory);
            currentError += raw * raw;
            resolvedError += out * out;
            bias += out;
            accepted += read(frame.temporalFeedback)[center + x].r > 0.f;
        }
        std::cout << "Camera pan scale=" << options.renderScale << " px=" << speed
            << " RMS=" << std::sqrt(currentError / 24.f) << " -> " << std::sqrt(resolvedError / 24.f)
            << " bias=" << bias / 24.f << " accepted=" << accepted << "/24" << std::endl;
        // 位置均方根误差至少降低四分之一，不能靠固定轮廓或拖尾降低帧差。
        check(resolvedError < .75f * .75f * currentError && std::abs(bias) < 24.f * .12f && accepted >= 18,
            "camera motion did not stabilize the reprojected edge");
        // 同时移走前景和移动相机，禁止把旧轮廓混入露出的背景。
        occluder.setVisible(false);
        camera.setPosition(start - glm::vec3(speed * 16.f * pixelWidth, 0, 0));
        const auto exposed = read(draw().temporalResolvedHistory);
        for (int x = -20; x <= 20; ++x)
            check(std::abs(exposed[center + x].r - .5f) < .002f, "panning revealed a stale silhouette");
        occluder.setVisible(true);
    };
    for (const float speed : {.125f, -.375f, 1.f}) measurePan(speed);
    options.upscaler = UpscalerMode::Taau;
    options.renderScale = .67f;
    measurePan(.125f);
    options.upscaler = UpscalerMode::NativeTaa;
    options.renderScale = 1.f;
    camera.setPosition(start);
    auto* neighbor = plane("coverage/neighbor", .49f * pixelWidth, .4f, false);
    neighbor->getTransform().setLocalPosition({pixelWidth, 0, 0});
    neighbor->getMeshes().front()->effectiveMaterialAsset()->material.emissiveColor = light;
    occluder.getTransform().setLocalScale({.49f * pixelWidth / .19f, 1, 1});
    occluder.getTransform().setLocalPosition({0, 0, 0});
    renderer.releaseViewHistory(options.viewId);
    for (int i = 0; i < 23; ++i) draw();
    const auto before = read(draw().temporalResolvedHistory);
    check(before[center - 1].a > 3.f && before[center].r > 2.f && before[center + 1].a < 3.f,
        "missing adjacent foreground and background samples");
    occluder.setVisible(false);
    const auto gap = draw();
    const auto gapInput = read(gap.currentSceneHistory);
    const auto gapOutput = read(gap.temporalResolvedHistory);
    std::cout << "Adjacent depth=" << gapInput[center].a << "/" << gapInput[center + 1].a
        << " raw/out=" << gapInput[center].r << "/" << gapOutput[center].r << std::endl;
    check(gapInput[center].a > 3.f && gapInput[center + 1].a < 3.f &&
        gapOutput[center] == gapInput[center],
        "adjacent surface retained a departed occluder");
    neighbor->setVisible(false);
    occluder.getTransform().setLocalScale({1, 1, 1});
    occluder.getTransform().setLocalPosition({-.19f + .5f * pixelWidth, 0, 0});

    // 轮廓位置不变，只有材质变暗。旁边的背景仍亮，颜色盒本身不能消除旧高亮。
    light = glm::vec3(.5f);
    occluder.setVisible(true);
    renderer.releaseViewHistory(options.viewId);
    for (int i = 0; i < 24; ++i) draw();
    light = glm::vec3(0.f);
    const auto dark = draw();
    check(read(dark.currentSceneHistory)[center].r < .1f &&
        read(dark.temporalFeedback)[center].r < .6f &&
        read(dark.temporalResolvedHistory)[center].r < .3f,
        "sudden lighting change was mistaken for stationary coverage");
    occluder.markMotionDiscontinuity();
    check(read(draw().temporalFeedback)[center].r == 0.f, "invalid foreground motion reused stationary coverage");

    // 相机和场景保持相对连续，但亮板整体熄灭。颜色盒仍含旁边亮背景的值，不能单靠颜色盒去拖影。
    light = glm::vec3(.5f);
    renderer.releaseViewHistory(options.viewId);
    for (int i = 0; i < 24; ++i) {
        camera.setPosition(start + glm::vec3((i - 24) * .1f * pixelWidth, 0.f, 0.f));
        draw();
    }
    light = glm::vec3(0.f);
    camera.setPosition(start);
    const auto movingDark = draw();
    const auto darkPixel = read(movingDark.temporalResolvedHistory)[center];
    std::cout << "Moving lighting change raw/out=" << read(movingDark.currentSceneHistory)[center].r
        << "/" << darkPixel.r << std::endl;
    check(read(movingDark.temporalFeedback)[center].r == 0.f &&
        darkPixel == read(movingDark.currentSceneHistory)[center], "moving coverage retained a sudden lighting change");

    // TAAU 中，65 列光栅的第 33 列会参与最近前景扩张，但某些抖动相位下，
    // 第 47–49 列输出的深度都只看到了背景。此时也必须尊重前景自身的无效标记。
    options.upscaler = UpscalerMode::Taau;
    options.renderScale = .67f;
    occluder.getTransform().setLocalPosition({.19f + pixelWidth * 61.f / 41.f, 0, 0});
    light = glm::vec3(.5f);
    renderer.releaseViewHistory(options.viewId);
    int omitted = 0;
    for (int i = 0; i < 32; ++i) {
        if (i >= 24) occluder.markMotionDiscontinuity();
        const auto frame = draw();
        // 选光栅中心右侧第一列落在板内、右侧第一个输出仍采样中心列的相位。
        if (i < 24 || 65.f / 97.f + frame.jitterPixels.x >= .5f) continue;
        const auto raw = read(frame.currentSceneHistory);
        check(frame.foregroundMotion && frame.sceneExtent == glm::ivec2(65, 41), "missing TAAU foreground data");
        const auto nearest = read(frame.foregroundMotion)[20 * 65 + 32];
        std::cout << "TAAU edge jitter=" << frame.jitterPixels.x << " center/right=" << raw[center].a << "/"
            << raw[center + 1].a << " nearest/expected=" << nearest.a << "/" << nearest.b << std::endl;
        check(raw[center].a > 3.f && raw[center + 1].a > 3.f && nearest.a > 2.f && nearest.a < 3.f && nearest.b == 0.f &&
            read(frame.temporalFeedback)[center].r == 0.f,
            "TAAU reused coverage behind an invalid foreground sample");
        ++omitted;
    }
    check(omitted > 0, "TAAU did not exercise an omitted foreground sample");
}

// 一个窗棂紧贴墙面，另一个前方有独立的细栏杆。两者在平移中都要保持亮线的总覆盖量。
template<class AddPlane, class Read>
void verifyMovingThinLines(Renderer& renderer, Scene& scene, Camera& camera, AddPlane plane, Read read) {
    RenderFrameOptions options;
    options.bloom.enabled = false;
    options.upscaler = UpscalerMode::NativeTaa;
    const auto start = camera.position();
    const float pixelWidthAtUnitDepth = 2.f * std::tan(.5f * glm::radians(camera.verticalFov())) / 61.f;
    constexpr int center = 30 * 97 + 48;
    constexpr float width = 1.35f;
    constexpr int warmup = 16, measured = 24;
    for (bool layered : {false, true}) {
        const float z = layered ? 0.f : -.99f;
        const float pixelWidth = (start.z - z) * pixelWidthAtUnitDepth;
        auto* line = plane(layered ? "coverage/frame" : "coverage/inlay", .5f * width * pixelWidth, z, false);
        line->getMeshes().front()->effectiveMaterialAsset()->material.emissiveColor = glm::vec3(2.5f);
        // 深度分别为 2.6、3 和 4。栏杆与墙同色，不改变亮线应有的宽度。
        const float railPixel = 2.6f * pixelWidthAtUnitDepth;
        auto* rail = layered ? plane("coverage/rail", .5f * railPixel, .4f, false) : nullptr;
        if (rail) rail->getTransform().setLocalPosition({1.6f * railPixel, 0, 0});
        renderer.releaseViewHistory(options.viewId);
        float inputError = 0.f, outputError = 0.f, bias = 0.f, peak = 0.f;
        for (int i = 0; i < warmup + measured; ++i) {
            const float shift = (i - 20) * .1f;
            camera.setPosition(start - glm::vec3(shift * pixelWidth, 0, 0));
            const auto frame = renderer.renderFrame(scene, camera, options);
            if (i < warmup) continue;
            if (!frame.nativeTaaApplied || !frame.temporalResolvedHistory || !frame.currentSceneHistory)
                throw std::runtime_error("native TAA missing during camera translation");
            const auto input = read(frame.currentSceneHistory);
            const auto output = read(frame.temporalResolvedHistory);
            float raw = 0.f, resolved = 0.f, brightest = 0.f;
            // 扣除墙面亮度 0.5，再除以亮线与墙的辐亮度差 2，积分结果为像素宽度。
            for (int x = -5; x <= 5; ++x) {
                raw += (input[center + x].r - .5f) / 2.f;
                resolved += (output[center + x].r - .5f) / 2.f;
                brightest = (std::max)(brightest, output[center + x].r);
            }
            inputError += (raw - width) * (raw - width);
            outputError += (resolved - width) * (resolved - width);
            bias += resolved - width;
            peak += brightest;
        }
        std::cout << "Thin line layered=" << layered << " width RMS=" << std::sqrt(inputError / measured)
            << " -> " << std::sqrt(outputError / measured) << " bias=" << bias / measured << " peak=" << peak / measured << std::endl;
        // 宽度均方根误差降至单帧采样的三分之一以内，平均偏差不超过 0.15 像素，峰值保留至少六成对比度。
        if (!(9.f * outputError <= inputError && std::abs(bias) <= .15f * measured && peak >= 1.7f * measured))
            throw std::runtime_error("camera translation lost thin-line stability or contrast");
        line->setVisible(false);
        camera.setPosition(start - glm::vec3(2.f * pixelWidth, 0, 0));
        const auto exposed = read(renderer.renderFrame(scene, camera, options).temporalResolvedHistory);
        for (int x = -5; x <= 5; ++x)
            if (std::abs(exposed[center + x].r - .5f) > .002f)
                throw std::runtime_error("camera translation retained a removed line");
        if (rail) rail->setVisible(false);
    }
    camera.setPosition(start);
}

// 宽两像素、间距两像素的竖条。半像素平移反复落在两个历史像素之间，
// 四分之一像素平移还能检出重投影核带来的位置漂移。
template<class AddPlane, class Read>
void verifyMovingGrating(Renderer& renderer, Scene& scene, Camera& camera, AddPlane plane, Read read) {
    RenderFrameOptions options;
    options.bloom.enabled = false;
    options.upscaler = UpscalerMode::NativeTaa;
    const auto start = camera.position();
    constexpr float z = -.99f;
    const float pixelWidth = (start.z - z) * 2.f * std::tan(.5f * glm::radians(camera.verticalFov())) / 61.f;
    std::array<SceneNode*, 19> bars{};
    for (int i = -9; i <= 9; ++i) {
        auto* bar = plane("coverage/grating", pixelWidth, z, false);
        bar->getTransform().setLocalPosition({4.f * i * pixelWidth, 0, 0});
        bar->getMeshes().front()->effectiveMaterialAsset()->material.emissiveColor = glm::vec3(2.5f);
        bars[i + 9] = bar;
    }
    for (float speed : {.5f, -.25f}) {
        renderer.releaseViewHistory(options.viewId);
        float squaredError = 0.f, contrast = 0.f, reference = 0.f;
        int samples = 0;
        for (int i = -24; i <= 32; ++i) {
            const float shift = (std::max)(i, 0) * speed;
            camera.setPosition(start - glm::vec3(shift * pixelWidth, 0, 0));
            const auto frame = renderer.renderFrame(scene, camera, options);
            if (!frame.nativeTaaApplied || !frame.temporalResolvedHistory)
                throw std::runtime_error("missing grating reconstruction");
            if (i <= 8) continue;
            const auto row = read(frame.temporalResolvedHistory);
            for (int x = -12; x < 12; ++x) {
                // 像素盒与最近亮条的交长即理论覆盖率。减去背景后按亮暗辐亮度差归一化。
                const float distance = std::abs(std::remainder(float(x) - shift, 4.f));
                const float expected = std::clamp(1.5f - distance, 0.f, 1.f);
                const float actual = (row[30 * 97 + 48 + x].r - .5f) * .5f;
                squaredError += (actual - expected) * (actual - expected);
                contrast += (actual - .5f) * (expected - .5f);
                reference += (expected - .5f) * (expected - .5f);
                ++samples;
            }
        }
        const float rms = std::sqrt(squaredError / samples);
        std::cout << "Moving grating px=" << speed << " RMS=" << rms
            << " contrast=" << contrast / reference << std::endl;
        // 用与理论条纹同相的投影测量对比度，错位或反相的边缘不能贡献清晰度。
        // 允许有限采样损失四分之一对比度，覆盖率均方根误差限制在六分之一像素内。
        if (!(rms < 1.f / 6.f && contrast > .75f * reference && contrast < 1.15f * reference))
            throw std::runtime_error("moving grating lost contrast or shifted position");

        // 两种速度在第 32 帧都正好移动整数个周期。停下后预留两轮相位和四帧过渡，
        // 随后整轮的条纹应保持稳定，中心与间隙的亮度差应恢复到理论值 2 的八成以上。
        float low = 2.5f, high = .5f;
        for (int i = 0; i < 28; ++i) {
            const auto frame = renderer.renderFrame(scene, camera, options);
            if (!frame.nativeTaaApplied || !frame.temporalResolvedHistory)
                throw std::runtime_error("missing stopped grating reconstruction");
            if (i < 20) continue;
            const auto row = read(frame.temporalResolvedHistory);
            constexpr int center = 30 * 97 + 48;
            low = (std::min)(low, row[center].r);
            high = (std::max)(high, row[center].r);
            if (!(row[center].r - row[center + 2].r > 1.6f))
                throw std::runtime_error("stopped grating did not recover contrast");
        }
        if (high - low > .002f) throw std::runtime_error("stopped grating retained phase flicker");
    }
    for (auto* bar : bars) bar->setVisible(false);
    camera.setPosition(start);
    renderer.releaseViewHistory(options.viewId);
}

// 大三角形的包围框覆盖全屏，实际只覆盖左下半幅。中间竖条写入更近的深度。
// 三层使用相同辐亮度，使反馈变化只来自透明响应和明确设置的背景运动。
template<class Context, class ReadColor>
void verifyTemporalCoverage(Context& context, ReadColor read) {
    const auto check = [](bool ok, const char* reason) {
        if (!ok) throw std::runtime_error(reason);
    };
    const auto width = context.windowsWidth, height = context.windowsHeight;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    Camera camera({0, 0, 3});
    Scene scene("Visible transparency");
    const auto plane = [&](const char* name, float radius, float z, bool triangle) {
        MeshAsset mesh;
        mesh.name = name;
        mesh.hasNormals = true;
        mesh.material = std::make_shared<MaterialAsset>();
        mesh.material->material.diffuseColor = glm::vec3(0);
        mesh.material->material.emissiveColor = glm::vec3(.5f);
        for (glm::vec2 corner : {glm::vec2(-1, -1), glm::vec2(1, -1), glm::vec2(-1, 1), glm::vec2(1, 1)}) {
            MeshVertex v{};
            v.position = {corner.x * radius, corner.y * 20.f, z};
            v.normal = {0, 0, 1};
            mesh.vertices.push_back(v);
            mesh.localBounds.encapsulate(v.position);
        }
        mesh.indices = {0, 1, 2};
        if (!triangle) mesh.indices.insert(mesh.indices.end(), {2, 1, 3});
        auto* node = attachViewerMesh(scene, assets, mesh, name, false);
        check(node != nullptr, "could not create transparency fixture");
        return node;
    };
    // 320 米处相隔 15 毫米的两块板必须分开，靠近后仍能看见 0.3 米处的前板。
    auto* inset = plane("coverage/inset", 20.f, -317.015f, false);
    auto* pane = plane("coverage/pane", 20.f, -317.f, false);
    pane->getMeshes().front()->effectiveMaterialAsset()->material.emissiveColor = glm::vec3(2.5f);
    RenderFrameOptions depthOptions;
    depthOptions.bloom.enabled = false;
    depthOptions.upscaler = UpscalerMode::NativeTaa;
    for (int i = 0; i < 16; ++i) {
        camera.setPosition({i * .04f, 0.f, 3.f});
        const auto frame = renderer.renderFrame(scene, camera, depthOptions);
        const auto sample = read(context, frame.currentSceneHistory)[30 * 97 + 48];
        check(sample.r > 2.49f && std::abs(sample.a - 320.f) < .01f, "distant pane lost depth precision");
    }
    camera.setPosition({0.f, 0.f, -316.7f});
    const auto close = renderer.renderFrame(scene, camera, depthOptions);
    const auto nearSample = read(context, close.currentSceneHistory)[30 * 97 + 48];
    check(nearSample.r > 2.49f && std::abs(nearSample.a - .3f) < .001f, "near pane was clipped");
    camera.setPosition({0.f, 0.f, 3.f});
    inset->setVisible(false);
    pane->setVisible(false);
    renderer.releaseViewHistory(depthOptions.viewId);
    auto* backdrop = plane("coverage/backdrop", 20.f, -1.f, false);
    auto* occluder = plane("coverage/occluder", .19f, .4f, false);
    auto* glass = plane("coverage/triangle", 20.f, 0.f, true);
    auto& material = glass->getMeshes().front()->effectiveMaterialAsset()->material;
    material.alphaMode = MaterialAlphaMode::Blend;
    RenderFrameOptions options;
    options.bloom.enabled = false;
    const auto draw = [&] {
        const auto frame = renderer.renderFrame(scene, camera, options);
        check(frame.appliedUpscaler == options.upscaler && frame.temporalFeedback &&
            frame.temporalFeedback->width() == 97 && frame.temporalFeedback->height() == 61, "missing temporal coverage output");
        if (glass->isVisibleSelf() && material.weightedTransparency)
            check(frame.weightedTransparencyDraws == 1, "weighted coverage silently routed to sorted blending");
        return read(context, frame.temporalFeedback);
    };
    const auto weight = [](const auto& image, int x, int y) { return image[97 * y + x].r; };
    for (bool upscale : {false, true}) for (bool weighted : {false, true}) {
        options.upscaler = upscale ? UpscalerMode::Taau : UpscalerMode::NativeTaa;
        options.renderScale = upscale ? .67f : 1.f;
        material.weightedTransparency = weighted;
        // 普通混合即使不透明度为一也缺少自身的稳定速度。
        material.opacity = weighted ? .45f : 1.f;
        renderer.releaseViewHistory(options.viewId);
        backdrop->getTransform().setLocalPosition({0, 0, 0});
        glass->setVisible(true);
        for (int tick = 0; tick < 8; ++tick) draw();
        const auto stable = draw();
        const float visible = weight(stable, 18, 20), hidden = weight(stable, 48, 16), outside = weight(stable, 80, 42);
        std::cout << "Visible coverage scale=" << options.renderScale << " weighted=" << weighted
            << " covered/occluded/outside=" << visible << "/" << hidden << "/" << outside << std::endl;
        check(visible == .125f && hidden == .875f && outside == .875f, "transparent bounds reduced opaque feedback");

        // 背景距相机 4 米，向右移 20 个显示像素。当前 x=81 所处位置原本不透明，前帧采样点 x=61 在玻璃内。
        glass->setVisible(false);
        const float shift = 20.f * 8.f * std::tan(.5f * glm::radians(camera.verticalFov())) / 61.f;
        backdrop->getTransform().setLocalPosition({shift, 0, 0});
        const auto moved = draw();
        const float vacated = weight(moved, 81, 14);
        const float clear = weight(moved, 81, 42);
        const float expected = .875f / (1.f + 20.f * (upscale ? 65.f / 97.f : 1.f) / 8.f);
        const auto recovery = draw();
        const float recovered = weight(recovery, 81, 14);
        // 反馈是 RGBA16F。运动后的微小插值残差可使 7/8 向下取到相邻半精度数，年龄仍须恰为八。
        constexpr float adjacentHalf = .875f - 1.f / 2048.f;
        std::cout << "Reprojected coverage vacated/outside/recovered=" << vacated << "/" << clear << "/" << recovered << std::endl;
        check(vacated == .125f && std::abs(clear - expected) < .001f && recovery[97 * 14 + 81].g == 8.f &&
            (recovered == .875f || recovered == adjacentHalf),
            "transparent coverage did not follow motion for exactly one frame");
        glass->setVisible(true);
        material.opacity = 0.f;
        // x=30 的底面在移动前后都在视野内，避开左侧新露出的 20 个像素。
        const float zero = weight(draw(), 30, 20);
        std::cout << "Zero alpha weight=" << zero << std::endl;
        check(zero == .875f || zero == adjacentHalf, "zero alpha caused a false transparent response");
    }

    // 分配、写入或采样失败均保留保守响应。遮罩写入失败不能把双缓冲中更早的内容发布给后帧。
    material.opacity = 1.f;
    material.weightedTransparency = false;
    options.upscaler = UpscalerMode::NativeTaa;
    options.renderScale = 1.f;
    backdrop->getTransform().setLocalPosition({0, 0, 0});
    const char* mask = "temporal/visible-transparency:color0";
    renderer.releaseViewHistory(options.viewId);
    const auto rejected = context.failedTextureCount;
    context.failTexture = mask;
    for (int i = 0; i < 8; ++i) draw();
    context.failTexture.clear();
    check(context.failedTextureCount > rejected && weight(draw(), 80, 42) == .125f, "missing previous coverage did not fall back");
    check(weight(draw(), 80, 42) == .875f, "coverage did not recover after allocation failure");
    context.failPass = mask;
    const auto skipped = draw();
    context.failPass.clear();
    check(weight(skipped, 80, 42) == .125f && weight(draw(), 80, 42) == .125f && weight(draw(), 80, 42) == .875f,
        "unwritten transparency response was published");
    const auto blocked = context.rejectedSampleTransitions;
    context.failSampleTransition = mask;
    const auto missing = draw();
    context.failSampleTransition.clear();
    check(context.rejectedSampleTransitions > blocked && weight(missing, 80, 42) == .125f,
        "coverage transition failure lost conservative response");

    // 透明物每八帧重复一次，即使同一相位颜色相同，也不能混入四帧前已离场的亮色。
    material.emissiveColor = glm::vec3(3.f);
    renderer.releaseViewHistory(options.viewId);
    for (int i = 0; i < 32; ++i) {
        const bool visible = i % 8 < 4;
        glass->setVisible(visible);
        const auto frame = renderer.renderFrame(scene, camera, options);
        if (i < 16) continue;
        constexpr int probe = 20 * 97 + 18;
        const float current = read(context, frame.currentSceneHistory)[probe].r;
        const float resolved = read(context, frame.temporalResolvedHistory)[probe].r;
        check(std::abs(current - (visible ? 3.f : .5f)) < .002f && std::abs(current - resolved) < .002f,
            "periodic transparent motion was treated as stationary coverage");
    }

    // 已收敛时写入失败，不得拿旧槽冒充新帧。恢复后需要重新观测完整周期。
    glass->setVisible(true);
    for (int i = 0; i < 24; ++i) draw();
    check(weight(draw(), 18, 20) == .875f, "static transparency did not converge");
    // 透明面没有独立速度。眼点微移时整个包围盒都满足亚像素限制，正常平移必须立即回退。
    const auto eye = camera.position();
    camera.setPosition(eye + glm::vec3(.00001f, 0.f, 0.f));
    check(weight(draw(), 18, 20) == .875f, "subpixel motion discarded stable transparent coverage");
    camera.setPosition(eye + glm::vec3(.002f, 0.f, 0.f));
    check(weight(draw(), 18, 20) > .125f, "slow static transparency rejected subpixel history");
    camera.setPosition(eye + glm::vec3(.02f, 0.f, 0.f));
    check(weight(draw(), 18, 20) == .125f, "moving transparency reused background motion");
    camera.setPosition(eye);
    for (int i = 0; i < 24; ++i) draw();
    // 瞬态附件可能由资源池复用，按实际绑定的着色器注入写入失败。
    ShaderHandle average(ShaderLibrary::TemporalPhaseShaderName());
    average.defines.emplace_back("ENGINE_PHASE_AVERAGE");
    context.watchedShader = assets.getShaderLibrary().getPassStrict(average, ShaderPassType::Forward);
    context.passFailure = Context::PassFailure::Draw;
    check(weight(draw(), 18, 20) == .125f && context.passFailure == Context::PassFailure::None,
        "unwritten phase average leaked stale coverage");
    context.watchedShader.reset();
    check(weight(draw(), 18, 20) == .875f, "failed average discarded valid phase samples");
    // 仅反馈着色器绑定遮罩失败，即使之前的相位采样成功也要保守回退。
    context.failPassTexture = mask;
    check(weight(draw(), 18, 20) == .125f, "mask binding failure bypassed transparent response");
    context.failPassTexture.clear();
    check(weight(draw(), 18, 20) == .875f, "mask binding did not recover");
    context.failPass = "temporal/phase:color0";
    const auto interrupted = draw();
    context.failPass.clear();
    check(weight(interrupted, 18, 20) == .125f && weight(draw(), 18, 20) == .125f,
        "failed phase capture leaked stale samples");
    for (int i = 0; i < 16; ++i) draw();
    check(weight(draw(), 18, 20) == .875f, "phase window did not recover");
    context.failPass = mask;
    const auto missingMask = draw();
    context.failPass.clear();
    check(weight(missingMask, 18, 20) == .125f, "missing transparent mask reused a phase window");

    // 即使指针不变，带写入用途的发光贴图也不能作为稳定透明材质的证据。
    TextureDesc mutableDesc;
    mutableDesc.width = mutableDesc.height = 1;
    mutableDesc.usage = TextureUsage::Sampled | TextureUsage::ColorAttachment;
    const unsigned char white[] = {255, 255, 255, 255};
    TextureUpload2D whitePixel{white, sizeof(white)};
    material.emissiveMap = context.createTexture2D(mutableDesc, &whitePixel);
    check(bool(material.emissiveMap), "missing writable emission texture");
    for (int i = 0; i < 24; ++i) draw();
    check(weight(draw(), 18, 20) == .125f, "writable emission map was treated as static");
    material.emissiveMap.reset();

    // 让亮竖条离场，同时背景右移 3/8 个显示像素。旧边界右侧第一个背景点的
    // 回查足迹横跨两层，但最近深度仍在背景。按实际捕获找边界，兼容不同网格的抖动。
    glass->setVisible(false);
    occluder->getMeshes().front()->effectiveMaterialAsset()->material.emissiveColor = glm::vec3(8.f);
    for (bool upscale : {false, true}) {
        renderer.releaseViewHistory(options.viewId);
        options.upscaler = upscale ? UpscalerMode::Taau : UpscalerMode::NativeTaa;
        options.exportColorClippedHistory = true;
        options.renderScale = upscale ? .67f : 1.f;
        backdrop->getTransform().setLocalPosition({0, 0, 0});
        occluder->setVisible(true);
        const auto seed = renderer.renderFrame(scene, camera, options);
        const auto previous = read(context, seed.temporalResolvedHistory);
        const int row = 30 * 97;
        int x = 48;
        while (x < 96 && previous[row + x].a < 3.f) ++x;
        check(x > 48 && x < 96 && previous[row + x - 1].r > previous[row + x].r + 1.f,
            "missing foreground discontinuity in temporal history");
        occluder->setVisible(false);
        const float shift = .375f * 8.f * std::tan(.5f * glm::radians(camera.verticalFov())) / 61.f;
        backdrop->getTransform().setLocalPosition({shift, 0, 0});
        const auto moved = renderer.renderFrame(scene, camera, options);
        const auto validated = read(context, moved.depthValidatedSceneHistory);
        const int at = row + x;
        std::cout << "Temporal footprint scale=" << options.renderScale << " foreground/background/validated="
            << previous[at - 1].r << "/" << previous[at].r << "/" << validated[at].r << std::endl;
        check(moved.appliedUpscaler == options.upscaler && validated[at].a > 3.f &&
            std::abs(validated[at].r - previous[at].r) < .002f,
            "fractional history lookup admitted foreground into the exposed background");
        check(validated[at - 1].a == 0.f && validated[row].a > 3.f &&
            std::abs(validated[row].r - previous[row].r) < .002f,
            "nearest-depth rejection or left edge clamp changed during temporal filtering");
    }
    backdrop->getTransform().setLocalPosition({0, 0, 0});
    verifyMovingThinLines(renderer, scene, camera, plane,
        [&](const Texture2D* texture) { return read(context, texture); });
    verifyMovingGrating(renderer, scene, camera, plane,
        [&](const Texture2D* texture) { return read(context, texture); });
    occluder->setVisible(true);
    verifyTemporalEdges(renderer, scene, camera, *occluder, plane,
        [&](const Texture2D* texture) { return read(context, texture); });
    renderer.resize(width, height);
}

} // 命名空间 realtimerenderingengine
