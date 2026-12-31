#pragma once

#include <glad.h>
#include <Engine/Assets/AssetManager.h>
#include <Engine/Base/Camera.h>
#include <Engine/Base/Light.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Renderer/RenderQueue.h>
#include <Engine/RHI/OpenGL/OpenGLRenderContext.h>
#include <Engine/Scene/Mesh.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Scene/SceneNode.h>
#include "../src/Example/ViewerScene.h"
#include <iostream>
#include <stdexcept>
#include <vector>

namespace directional_cache_test {
using namespace realtimerenderingengine;

inline void verify() {
    constexpr int side = 64;
    constexpr int center = side * (side / 2) + side / 2;
    OpenGLRenderContext context;
    context.windowsWidth = context.windowsHeight = side;
    AssetManager assets(context, ".");
    Scene scene("Directional shadow cache");
    const auto demo = addViewerShadowDemo(scene, assets);
    if (!demo.caster || !demo.light) throw std::runtime_error("directional cache fixture missing");
    Camera camera(demo.cameraPosition);
    Renderer renderer(context, assets);
    renderer.resize(side, side);
    RenderFrameOptions options;
    auto& settings = demo.light->getLight()->directionalShadow;
    auto& mesh = *demo.caster->getMeshes().at(0);
    auto& transform = demo.caster->getTransform();
    const auto position = viewerShadowDemoOrigin + glm::vec3(-2.4f, 0.f, 2.f);
    const auto direction = demo.light->getLight()->direction;

    struct Frame {
        std::vector<glm::vec4> pixels;
        unsigned draws;
        float red() const { return pixels.at(center).r; }
    };
    const auto capture = [&](unsigned casters = 1) {
        const auto frame = renderer.renderFrame(scene, camera, options);
        const auto& stats = renderer.getRenderStats();
        if (!frame.color || frame.color->width() != side || frame.color->height() != side ||
            renderer.getLastRenderGraphStats().failedPassCount || stats.shadowItems != casters)
            throw std::runtime_error("directional cache lost a caster or a render pass");
        Frame result{std::vector<glm::vec4>(side * side),
            stats.shadowInstancing.draws + stats.shadowInstancing.singles};
        context.bindTexture2D(0, frame.color);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, result.pixels.data());
        if (glGetError() != GL_NO_ERROR) throw std::runtime_error("directional cache readback failed");
        return result;
    };
    const auto repeat = [&](const char* reason) {
        const auto first = capture();
        const auto second = capture();
        // 统计提交的投射体与实际绘制分开检查，避免用剔除冒充复用。
        if (!first.draws || second.draws || first.pixels != second.pixels)
            throw std::runtime_error(reason);
        return first;
    };

    for (const unsigned count : {1u, 3u}) {
        settings.width = 383;
        settings.height = 271;
        settings.cascadeCount = count;
        if (count > 1) {
            // 接收面距相机 5 米，在当前三级分割的第二级，用诊断色排除单区回退。
            settings.visualizeCascades = true;
            if (!(capture().pixels[center].g > .8f)) throw std::runtime_error("CSM fallback in cache fixture");
            settings.visualizeCascades = false;
            settings.width = 385;
        }
        const auto shaded = repeat("static directional shadow was not reused");
        // 屏外投射体只遮住接收面中央，右侧四分之一处仍然受光。
        if (!(shaded.pixels[center + side / 4].r - shaded.red() > .2f))
            throw std::runtime_error("directional cache fixture lacks shadow contrast");
        transform.setLocalPosition(position + glm::vec3(0, 1.5f, 0));
        const auto moved = repeat("moving a caster did not refresh the cached shadow");
        if (!(moved.red() - shaded.red() > .2f)) throw std::runtime_error("old caster footprint remained");
        demo.caster->setVisible(false);
        const auto hidden = capture(0);
        if (hidden.draws || hidden.pixels == moved.pixels)
            throw std::runtime_error("hidden caster remained in the shadow map");
        transform.setLocalPosition(position);
        demo.caster->setVisible(true);
        const auto restored = repeat("restored caster did not refresh shadows");
        if (restored.pixels != shaded.pixels) throw std::runtime_error("restored caster mismatch");

        if (!mesh.setMaterialOverride("alphaMode", MaterialAlphaMode::Mask) ||
            !mesh.setMaterialOverride("opacity", 0.f))
            throw std::runtime_error("shadow mask setup failed");
        const auto masked = repeat("mask change did not refresh shadows");
        if (!(masked.red() - shaded.red() > .2f) || !mesh.setMaterialOverride("opacity", 1.f))
            throw std::runtime_error("discarded mask still cast a shadow");
        if (repeat("mask opacity was not refreshed").pixels != shaded.pixels)
            throw std::runtime_error("opaque mask did not restore shadows");
        demo.light->getLight()->direction = {.65f, 0.f, -1.f};
        if (!(repeat("light direction was not refreshed").red() - shaded.red() > .2f))
            throw std::runtime_error("old directional projection remained");
        demo.light->getLight()->direction = direction;
        if (repeat("restored direction was not refreshed").pixels != shaded.pixels)
            throw std::runtime_error("restored light projection mismatch");
        const int width = settings.width;
        settings.width = 0;
        const auto disabled = capture(0);
        if (disabled.draws || !(disabled.red() - shaded.red() > .2f))
            throw std::runtime_error("disabled shadow still affected receiver");
        settings.width = width;
        // 允许保留未改变的有效深度，或重新绘制一次；不能使用空的同尺寸目标。
        if (capture().pixels != shaded.pixels || capture().draws)
            throw std::runtime_error("same-size shadow reopen mismatch");
        settings.height += 32;
        if (!(repeat("resized shadow was not refreshed").red() < .15f))
            throw std::runtime_error("resized shadow missed receiver");
        mesh.resetMaterialInstance();
        std::cout << "Directional cache: cascades=" << count << " draws=" << shaded.draws
                  << "->0 center=" << shaded.red() << " lit=" << moved.red() << '\n';
    }
}

} // 命名空间 directional_cache_test
