#pragma once

#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include "../src/Example/ViewerScene.h"
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace realtimerenderingengine {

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
    auto* backdrop = plane("coverage/backdrop", 20.f, -1.f, false);
    auto* occluder = plane("coverage/occluder", .19f, .4f, false);
    auto* glass = plane("coverage/triangle", 20.f, 0.f, true);
    auto& material = glass->getMeshes().front()->materialAsset->material;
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

    // 让亮竖条离场，同时背景右移 3/8 个显示像素。旧边界右侧第一个背景点的
    // 回查足迹横跨两层，但最近深度仍在背景。按实际捕获找边界，兼容不同网格的抖动。
    glass->setVisible(false);
    occluder->getMeshes().front()->materialAsset->material.emissiveColor = glm::vec3(8.f);
    for (bool upscale : {false, true}) {
        renderer.releaseViewHistory(options.viewId);
        options.upscaler = upscale ? UpscalerMode::Taau : UpscalerMode::NativeTaa;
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
    renderer.resize(width, height);
}

} // 命名空间 realtimerenderingengine
