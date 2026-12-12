#pragma once

#include "hdr_test_source.h"
#include "../src/Example/ViewerScene.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Base/Camera.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include <cmath>

namespace shader_test {

inline void writePbrGridPreview(const std::filesystem::path& path, const glm::ivec2& extent,
    const std::vector<glm::vec4>& display) {
    require(display.size() == std::size_t(extent.x * extent.y), "PBR preview readback dimensions differ");
    std::ofstream output(path, std::ios::binary);
    output << "P6\n" << extent.x << ' ' << extent.y << "\n255\n";
    // 显示附件仍是线性的。按 sRGB 编码，并将底部为首行的附件翻为 PPM 顶行。
    for (int y = extent.y - 1; y >= 0; --y) {
        for (int x = 0; x < extent.x; ++x) {
            const auto color = glm::clamp(glm::vec3(display[y * extent.x + x]), 0.f, 1.f);
            for (int channel = 0; channel < 3; ++channel) {
                const auto value = color[channel];
                const float encoded = value <= .0031308f ? 12.92f * value : 1.055f * std::pow(value, 1.f / 2.4f) - .055f;
                output.put(static_cast<char>(static_cast<unsigned char>(std::lround(encoded * 255.f))));
            }
        }
    }
    output.close();
    require(static_cast<bool>(output), "PBR preview could not be written");
}

struct PbrGridSamples {
    std::array<std::array<float, realtimerenderingengine::ViewerPbrGrid::columnCount>, 2> peaks{};
    float normalBefore = 0.f;
    float normalAfter = 0.f;
    float tiltedLeft = 0.f;
    float tiltedRight = 0.f;
};

template<class BeginFrame, class EndFrame, class ReadPixels>
PbrGridSamples verifyPbrGrid(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, EndFrame endFrame, ReadPixels readPixels, const std::filesystem::path* outputPath) {
    using namespace realtimerenderingengine;
    const glm::ivec2 extent{361, 201};
    IncludeSources inputs(backend);
    // 等距柱状图的 +Z 方向对应 u=0.75、v=0.5。用有限亮斑与低亮背景分离镜面热点。
    writeRadianceHdr(inputs, "hotspot.hdr", 96, 48, [](int x, int y) {
        const glm::vec2 offset(x + .5f - 72.f, y + .5f - 24.f);
        return glm::vec3(glm::dot(offset, offset) <= 16.f ? 22.f : .09375f);
    });
    std::string normalMap = "P6\n1 1\n255\n";
    // 切线空间朝 +X 偏转，检查同一球面片元的反射是否离开 +Z 热点。
    normalMap.append({static_cast<char>(245), static_cast<char>(128), static_cast<char>(193)});
    inputs.write("tilted-normal.ppm", normalMap);

    AssetManager assets(context, ".");
    Scene scene("PBR sphere grid");
    const auto grid = addViewerPbrGrid(scene, assets);
    require(grid && assets.getMeshResourceStats().resourceCount == 1, "PBR grid did not share sphere geometry");
    scene.setEnvironmentHdrPath((inputs.root / "hotspot.hdr").generic_string());
    const Camera camera(grid.cameraPosition);
    const auto view = camera.getView(float(extent.x) / extent.y);
    Renderer renderer(context, assets);
    renderer.resize(extent.x, extent.y);
    RenderFrameOptions options;
    options.clearColor = {.023f, .026f, .031f, 1.f};
    options.display.enabled = outputPath != nullptr;
    options.display.exposure = 1.f;
    const auto capture = [&](const char* name) {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == 0, "PBR grid frame was not published");
        // 复用 Viewer 的几何和当前帧视图，在十个球的中心投影处逐个验证共享 BVH。
        const auto& source = grid.spheres.front().front()->getMeshes().front()->source;
        for (const auto& row : grid.spheres) {
            for (const auto* node : row) {
                const auto& mesh = *node->getMeshes().front();
                const auto clip = frame.view.viewProjection() * glm::vec4(node->getTransform().localPosition(), 1);
                const auto pixel = (glm::vec2(clip) / clip.w * glm::vec2(.5f, -.5f) + .5f) * glm::vec2(extent);
                const auto hit = scene.pickFace(frame.view, pixel, glm::vec2(extent));
                require(mesh.source == source && hit && hit->node == node->getId() && hit->slot == mesh.slotId(),
                    "PBR sphere pick did not match the displayed geometry");
            }
        }
        const auto pixels = readPixels(*frame.color);
        require(pixels.size() == std::size_t(extent.x * extent.y), "PBR grid HDR readback dimensions differ");
        if (outputPath) {
            require(frame.displayColor != nullptr, "PBR grid preview is unavailable");
            writePbrGridPreview(*outputPath / (std::string(backend) + "-" + name + ".ppm"), extent, readPixels(*frame.displayColor));
        }
        return pixels;
    };
    const auto projectSphere = [&](const SceneNode& sphere) {
        const auto clip = view.projection * view.view * glm::vec4(sphere.getTransform().localPosition(), 1.f);
        return glm::ivec2((glm::vec2(clip) / clip.w * .5f + .5f) * glm::vec2(extent));
    };
    const auto luma = [&](const std::vector<glm::vec4>& pixels, glm::ivec2 sample) {
        const auto value = glm::dot(glm::vec3(pixels[sample.y * extent.x + sample.x]), glm::vec3(.2126f, .7152f, .0722f));
        require(std::isfinite(value) && value >= 0.f, "PBR grid contains invalid HDR samples");
        return value;
    };
    const auto baseline = capture("base");
    PbrGridSamples result;
    for (std::size_t row = 0; row < grid.spheres.size(); ++row) {
        for (std::size_t column = 0; column < grid.spheres[row].size(); ++column) {
            const auto center = projectSphere(*grid.spheres[row][column]);
            for (int y = -7; y <= 7; ++y) {
                for (int x = -7; x <= 7; ++x) {
                    if (x * x + y * y > 49) continue;
                    result.peaks[row][column] = (std::max)(result.peaks[row][column], luma(baseline, center + glm::ivec2(x, y)));
                }
            }
        }
    }
    const auto& metal = result.peaks[1];
    const auto& dielectric = result.peaks[0];
    std::cout << backend << " PBR grid HDR peaks, dielectric:";
    for (const auto value : dielectric) std::cout << ' ' << value;
    std::cout << ", metal:";
    for (const auto value : metal) std::cout << ' ' << value;
    std::cout << '\n';
    require(metal[0] > 1.f && metal[0] > metal[2] * 1.25f && metal[2] > metal[4] * 1.25f &&
        std::is_sorted(metal.rbegin(), metal.rend()) && std::is_sorted(dielectric.rbegin(), dielectric.rend()),
        "increasing roughness did not consistently dim the HDR hotspot");
    require(metal[0] > dielectric[0] + .2f, "the polished metal did not retain a brighter HDR hotspot than the dielectric");

    auto& tiltedSphere = *grid.spheres[1][2];
    auto texture = assets.loadTexture2D((inputs.root / "tilted-normal.ppm").generic_string(), false);
    require(texture != nullptr, "PBR grid normal fixture texture could not be uploaded");
    require(tiltedSphere.getMeshes().front()->ensureMaterialInstance().overrides.set("map.normal", texture),
        "invalid grid normal map");
    const auto tilted = capture("tilted-normal");
    const auto center = projectSphere(tiltedSphere);
    result.normalBefore = luma(baseline, center);
    result.normalAfter = luma(tilted, center);
    // +X 切线偏转会让高光落到球面法线原本偏向 -X 的左侧。取对称区域均值以避开像素级峰值漂移。
    constexpr int firstColumn = 10, lastColumn = 17, halfHeight = 6;
    for (int y = -halfHeight; y <= halfHeight; ++y) {
        for (int x = firstColumn; x <= lastColumn; ++x) {
            result.tiltedLeft += luma(tilted, center + glm::ivec2(-x, y));
            result.tiltedRight += luma(tilted, center + glm::ivec2(x, y));
        }
    }
    constexpr int sampleCount = (lastColumn - firstColumn + 1) * (2 * halfHeight + 1);
    result.tiltedLeft /= sampleCount;
    result.tiltedRight /= sampleCount;
    std::cout << backend << " PBR grid center before / after normal tilt=" << result.normalBefore << '/' << result.normalAfter
              << ", tilted left / right HDR luma=" << result.tiltedLeft << '/' << result.tiltedRight << '\n';
    require(result.normalBefore > result.normalAfter + .1f && result.normalBefore > result.normalAfter * 1.5f,
        "tilting the shading normal did not move the reflection away from the HDR hotspot");
    require(result.tiltedLeft > result.tiltedRight + .08f && result.tiltedLeft > result.tiltedRight * 1.5f,
        "positive tangent-space X did not move the hotspot to the left of the sphere");

    return result;
}

} // 命名空间 shader_test 结束
