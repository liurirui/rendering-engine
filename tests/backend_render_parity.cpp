#include "gpu_test_arguments.h"
#include <glad.h>
#include "mesh_upload_fixture.h"
#include <Engine/Assets/AssetManager.h>
#include <Application/ProjectDocument.h>
#include <Engine/Assets/ModelLoadQueue.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Base/Logger.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Renderer/SceneExtraction.h>
#include <Engine/Renderer/FullscreenQuad.h>
#include <Engine/Renderer/RenderTarget.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Renderer/RenderQueue.h>
#include <Engine/Renderer/DeformationDraw.h>
#include <Engine/Renderer/Shadow/DirectionalShadow.h>
#include <RHI/OpenGL/OpenGLRenderContext.h>
#include <RHI/Shader.h>
#include <RHI/ShaderLayout.h>
#include <RHI/Vulkan/VulkanRenderContext.h>
#include <RHI/Vulkan/VulkanUpload.h>
#include "compute_buffer_fixture.h"
#include "analytic_fog_fixture.h"
#include "cluster_light_fixture.h"
#include "compute_image_fixture.h"
#include "compute_sampled_fixture.h"
#include "compute_volume_fixture.h"
#include "display_test_scene.h"
#include "forward_plus_fixture.h"
#include "froxel_fog_fixture.h"
#include "froxel_directional_fixture.h"
#include "froxel_local_lighting_fixture.h"
#include "froxel_local_shadow_fixture.h"
#include "froxel_temporal_fixture.h"
#include "transparent_fog_fixture.h"
#include "ibl_cache_fixture.h"
#include "depth_hierarchy_fixture.h"
#include "opaque_color_fixture.h"
#include "screen_space_ao_fixture.h"
#include "screen_space_reflection_fixture.h"
#include "scene_transmission_fixture.h"
#include "weighted_transparency_fixture.h"
#include "pbr_grid_fixture.h"
#include "luminance_meter_fixture.h"
#include "auto_exposure_fixture.h"
#include "filmic_fixture.h"
#include "scene_grade_fixture.h"
#include "depth_of_field_fixture.h"
#include "volume_profile_render_fixture.h"
#include "shader_include_fixture.h"
#include "shader_layout_fixture.h"
#include "../src/Example/ViewerScene.h"
#include "../src/Example/ViewerSession.h"
#include "../src/Example/ViewerProjects.h"
#include "Viewer/ViewerReplayFixture.h"
#include "../src/Example/OpenGLPresentation.h"
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include "../src/Example/ViewerTemporalInput.h"
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <thread>
#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace realtimerenderingengine;
using Window = std::unique_ptr<GLFWwindow, decltype(&glfwDestroyWindow)>;
constexpr int extent = 64;
using FrameCallback = std::function<void()>;
using ReadPixel = std::function<glm::vec4(const Texture2D&, int, int)>;
using ReadPixels = std::function<std::vector<glm::vec4>(const Texture2D&)>;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class ShadowTestOpenGLContext final : public OpenGLRenderContext {
public:
    int failLocalShadowTile = 0;
    bool failSceneHdr = false;

    bool beginRendering(FrameBufferInfo& framebuffer) override {
        // 只拒绝局部图集的指定瓦片，已录制的其他瓦片和前向阶段仍走实际后端。
        const auto* depth = framebuffer.depthStencilAttachment.texture;
        if (failSceneHdr && depth && depth->desc().debugName == "scene/hdr:depth") {
            failSceneHdr = false;
            return false;
        }
        if (failLocalShadowTile > 0 && framebuffer.area.width > 0 && depth &&
            depth->desc().debugName == "shadow/local-atlas:depth" && --failLocalShadowTile == 0) return false;
        return OpenGLRenderContext::beginRendering(framebuffer);
    }
};

class TransparentFogVulkanContext final : public compute_test::DoFTestContext<compute_test::ExposureTestContext<VulkanRenderContext>> {
    using Base = compute_test::DoFTestContext<compute_test::ExposureTestContext<VulkanRenderContext>>;

public:
    void rejectNextFogMedium() { rejectMedium_ = true; }
    bool rejectedMedium() const { return rejectedMedium_; }
    bool failSceneHdr = false;

    bool beginRendering(FrameBufferInfo& framebuffer) override {
        const auto* depth = framebuffer.depthStencilAttachment.texture;
        if (failSceneHdr && depth && depth->desc().debugName == "scene/hdr:depth") {
            failSceneHdr = false;
            return false;
        }
        // 保留曝光夹具对诊断帧的拒绝，只在命中此处的场景故障时提前返回。
        return Base::beginRendering(framebuffer);
    }

    bool bindPassTexture3D(std::uint32_t slot, const Texture2D& texture) override {
        if (rejectMedium_ && slot == 18 && texture.desc().debugName == "fog/medium") {
            rejectMedium_ = false;
            rejectedMedium_ = true;
            return false;
        }
        return Base::bindPassTexture3D(slot, texture);
    }

private:
    bool rejectMedium_ = false;
    bool rejectedMedium_ = false;
};

struct Sample {
    glm::vec4 color{0.0f};
    glm::vec4 displayColor{0.0f};
    std::size_t visible = 0;
    bool picked = false;
};

std::array<float, 2> verifyDirectionalShadows(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel, const char* label) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    Scene nearOrigin("Directional shadow at origin"), distant("Directional shadow far from origin");
    const auto nearbyDemo = addViewerShadowDemo(nearOrigin, assets, glm::vec3(0));
    const auto distantDemo = addViewerShadowDemo(distant, assets);
    require(nearbyDemo.caster && distantDemo.caster, "directional shadow Viewer fixtures could not be created");
    Renderer renderer(context, assets);
    renderer.resize(extent, extent);
    RenderFrameOptions options;
    const auto capture = [&](Scene& scene, const ViewerShadowDemo& demo, bool direct = false) {
        const Camera camera(demo.cameraPosition);
        beginFrame();
        const auto frame = direct ? renderer.renderFrame(extractRenderFrameInput(scene), camera, options)
            : renderer.renderFrame(scene, camera, options);
        endFrame();
        const auto& stats = renderer.getRenderStats();
        require(frame.color && stats.visibleItems == 1 && stats.culledItems == 1,
            "the receiver must be the only visible mesh in the directional shadow fixture");
        return std::array<float, 2>{readPixel(*frame.color, extent / 2, extent / 2).r,
            readPixel(*frame.color, extent * 3 / 4, extent / 2).r};
    };
    const auto closePixels = [](const auto& a, const auto& b) {
        return std::abs(a[0] - b[0]) < .025f && std::abs(a[1] - b[1]) < .025f;
    };
    const auto nearPixels = capture(nearOrigin, nearbyDemo);
    const auto fitted = capture(distant, distantDemo);
    require(renderer.getRenderStats().shadowItems == 1 && closePixels(nearPixels, fitted) && fitted[1] - fitted[0] > .2f,
        "far directional shadow missed the receiver or no longer matches the near-origin reference");

    auto& caster = *distantDemo.caster->getMeshes().front();
    caster.castShadows = false;
    const auto unshadowed = capture(distant, distantDemo);
    caster.castShadows = true;
    require(unshadowed[0] - fitted[0] > .2f && std::abs(unshadowed[1] - fitted[1]) < .025f,
        "the offscreen caster did not cause the shadow contrast");
    distantDemo.light->getLight()->directionalShadow.fitCamera = false;
    require(closePixels(capture(distant, distantDemo), unshadowed), "the fixed reference unexpectedly shaded the distant receiver");
    distantDemo.light->getLight()->directionalShadow.fitCamera = true;

    distantDemo.caster->getTransform().setLocalScale({-1, 1, 1});
    options.jitterPixels = {.5f, -.5f};
    require(closePixels(capture(distant, distantDemo, true), fitted), "direct input, negative scale or jitter lost the directional shadow");
    options.jitterPixels = {};
    distantDemo.caster->getTransform().setLocalScale({1, 1, 1});
    distantDemo.caster->getTransform().setLocalRotation({0, 180, 0});
    require(closePixels(capture(distant, distantDemo), unshadowed), "the one-sided back face changed the shadow map");
    auto& material = caster.ensureMaterialInstance().overrides;
    require(material.set("doubleSided", true), "failed to set doubleSided");
    require(closePixels(capture(distant, distantDemo), fitted), "the double-sided back face stopped casting shadows");
    require(material.set("alphaMode", MaterialAlphaMode::Mask), "failed to set alphaMode");
    require(material.set("opacity", 0.f), "failed to set opacity");
    require(closePixels(capture(distant, distantDemo), unshadowed), "the alpha mask did not discard the offscreen caster");
    std::cout << label << " directional shadow: near " << nearPixels[0] << ", far " << fitted[0] << ", lit " << unshadowed[0]
              << ", translated offscreen caster, legacy fixed reference, negative scale, double sided and mask verified\n";
    return fitted;
}

void verifyDirectionalCascades(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel, const char* label) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    Scene scene("Directional shadow cascades");
    const auto demo = addViewerShadowDemo(scene, assets);
    require(demo.caster != nullptr, "could not create the cascade fixture");
    auto& settings = demo.light->getLight()->directionalShadow;
    settings.width = 191;
    settings.height = 137;
    Renderer renderer(context, assets);
    renderer.resize(extent, extent);
    RenderFrameOptions options;
    const auto capture = [&](float distance) {
        Camera camera(demo.cameraPosition + glm::vec3(0, 0, distance - 5.f));
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == 0,
            "directional shadow atlas graph could not render");
        endFrame();
        return glm::vec3(readPixel(*frame.color, extent / 2, extent / 2));
    };
    const std::array<glm::vec3, 4> colors = {
        glm::vec3(.9f, .15f, .15f), glm::vec3(.15f, .9f, .15f),
        glm::vec3(.15f, .15f, .9f), glm::vec3(.9f, .75f, .15f)
    };
    for (const unsigned int count : {3u, 4u}) {
        settings.cascadeCount = count;
        const Camera camera(demo.cameraPosition);
        const RenderQueue queue;
        const auto plan = planDirectionalShadows(camera.getView(1.f), demo.light->getLight()->direction, settings, queue).cascades;
        require(plan && plan->count == count, "could not plan all requested directional cascade views");
        float startDistance = Camera::nearPlane;
        for (unsigned int index = 0; index < count; ++index) {
            const auto& cascade = plan->views[index];
            const float sampleDistance = .5f * (startDistance + cascade.blendStartDistance);
            settings.visualizeCascades = true;
            require(glm::length(capture(sampleDistance) - colors[index]) < .01f,
                "the shadow diagnostic did not select the expected cascade");
            settings.visualizeCascades = false;
            require(capture(sampleDistance).r < .15f, "the expected cascade tile did not occlude its receiver");
            if (index + 1 < count) {
                const float seam = .5f * (cascade.blendStartDistance + cascade.endDistance);
                settings.visualizeCascades = true;
                const auto expected = .5f * (colors[index] + colors[index + 1]);
                require(glm::length(capture(seam) - expected) < .01f, "adjacent directional cascades did not blend at the seam");
                settings.visualizeCascades = false;
                require(capture(seam).r < .15f, "shadow coverage broke inside the cascade overlap");
            }
            startDistance = cascade.endDistance;
        }
        require(capture(settings.maxDistance + 1.f).r > .3f, "shadow atlas was sampled beyond the last cascade");
    }
    std::cout << label << " directional CSM: 3 and 4 tiles, all debug colors, blended seams and last-distance cutoff verified\n";
}

void verifyDirectionalShadowQuality(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixels& readPixels, const char* backend, const std::filesystem::path* evidence = nullptr) {
    constexpr int size = 320;
    AssetManager assets(context, ".");
    Scene scene("Directional shadow quality");
    const auto demo = addViewerShadowDemo(scene, assets);
    require(demo.caster != nullptr, "could not create the directional shadow quality fixture");
    auto& settings = demo.light->getLight()->directionalShadow;
    settings.width = 191;
    settings.height = 137;
    settings.cascadeCount = 3;
    auto& receiver = *scene.getRootChildren().front()->getMeshes().front();
    auto& caster = *demo.caster->getMeshes().front();
    Renderer renderer(context, assets);
    renderer.resize(size, size);
    RenderFrameOptions options;
    Camera camera(demo.cameraPosition);
    const auto capture = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == 0, "directional quality frame failed");
        endFrame();
        auto pixels = readPixels(*frame.color);
        require(pixels.size() == size * size, "directional quality readback used the wrong extent");
        return pixels;
    };
    const auto saveImage = [&](const char* name, const std::vector<glm::vec4>& pixels) {
        if (!evidence) return;
        std::ofstream image(*evidence / (std::string(backend) + "-" + name + ".ppm"), std::ios::binary);
        image << "P6\n" << size << ' ' << size << "\n255\n";
        for (int y = size - 1; y >= 0; --y) {
            for (int x = 0; x < size; ++x) {
                const auto color = glm::clamp(glm::vec3(pixels[y * size + x]), glm::vec3(0.f), glm::vec3(1.f));
                const unsigned char rgb[]{static_cast<unsigned char>(std::lround(255.f * color.r)),
                    static_cast<unsigned char>(std::lround(255.f * color.g)), static_cast<unsigned char>(std::lround(255.f * color.b))};
                image.write(reinterpret_cast<const char*>(rgb), sizeof(rgb));
            }
        }
        require(static_cast<bool>(image), "could not write a directional shadow image");
    };
    const auto red = [size](const std::vector<glm::vec4>& pixels, int y) { return pixels[y * size + size / 2].r; };
    constexpr int litProbe = 3 * size / 4;
    caster.castShadows = false;
    const auto unshadowed = capture();
    caster.castShadows = true;
    receiver.castShadows = true;
    const std::array filters{DirectionalShadowFilter::Hard, DirectionalShadowFilter::PCF3x3, DirectionalShadowFilter::PCF5x5};
    const char* filterNames[]{"hard", "pcf3", "pcf5"};
    std::array<int, 3> transitionPixels{};
    for (std::size_t index = 0; index < filters.size(); ++index) {
        settings.filter = filters[index];
        const auto pixels = capture();
        saveImage(filterNames[index], pixels);
        require(red(pixels, size / 2) < .15f && std::abs(red(pixels, litProbe) - red(unshadowed, litProbe)) < .02f,
            "the directional filter lost occlusion or left visible self-shadow on the lit receiver");
        for (int y = size / 2; y <= litProbe; ++y) {
            const float value = red(pixels, y);
            if (value > .15f && value < .59f) ++transitionPixels[index];
        }
    }
    require(transitionPixels[0] < transitionPixels[1] && transitionPixels[1] < transitionPixels[2],
        "varying the directional PCF radius did not change the measured edge width");

    settings.filter = DirectionalShadowFilter::PCF3x3;
    const RenderQueue emptyQueue;
    const auto plan = planDirectionalShadows(camera.getView(1.f), demo.light->getLight()->direction, settings, emptyQueue).cascades;
    require(plan && plan->views[0].endDistance < 5.f && plan->views[1].blendStartDistance > 5.f,
        "camera motion fixture did not start in the interior of cascade two");
    const auto rows = glm::transpose(plan->views[1].clipFromWorld);
    const float worldTexel = 2.f / (static_cast<float>(settings.height) * glm::length(glm::vec3(rows[1])));
    const float startY = std::round(demo.cameraPosition.y / worldTexel) * worldTexel;
    const float receiverZ = demo.cameraPosition.z - 5.f;
    const float shadowEdgeThreshold = .37f;
    constexpr std::array offsets{0.f, .25f, .75f};
    constexpr std::array imageNames{"grid-aligned", "grid-subtexel", "grid-next-texel"};
    std::array<float, offsets.size()> edges{};
    std::ofstream measurements;
    if (evidence) {
        measurements.open(*evidence / (std::string(backend) + "-motion.csv"));
        measurements << "camera_offset_texels,camera_y,shadow_edge_world_y,shadow_texel_world_units\n";
    }
    for (std::size_t index = 0; index < offsets.size(); ++index) {
        camera.setPosition({demo.cameraPosition.x, startY + offsets[index] * worldTexel, demo.cameraPosition.z});
        const auto pixels = capture();
        saveImage(imageNames[index], pixels);
        int y = size / 2;
        while (y <= litProbe && red(pixels, y) < shadowEdgeThreshold) ++y;
        require(y > size / 2 && y <= litProbe, "the panning fixture did not find a lit-to-shadow boundary");
        const float previous = red(pixels, y - 1);
        const float fraction = (shadowEdgeThreshold - previous) / (red(pixels, y) - previous);
        const glm::vec2 displayPoint(size * .5f + .5f, static_cast<float>(size - y) + .5f - fraction);
        glm::vec3 origin, direction;
        require(camera.getView(1.f).screenRay(displayPoint, {size, size}, origin, direction) && direction.z != 0.f,
            "could not reconstruct the receiver position of the shadow edge");
        edges[index] = origin.y + direction.y * ((receiverZ - origin.z) / direction.z);
        if (evidence) measurements << offsets[index] << ',' << camera.position().y << ',' << edges[index] << ',' << worldTexel << '\n';
    }
    if (evidence) require(static_cast<bool>(measurements), "could not write the directional shadow measurements");
    const float smallest = (std::min)({edges[0], edges[1], edges[2]});
    const float largest = (std::max)({edges[0], edges[1], edges[2]});
    const float worldPixel = 10.f * std::tan(glm::radians(camera.verticalFov() * .5f)) / size;
    require(largest - smallest < 2.f * worldPixel, "the world-space shadow edge moved more than two display pixels");

    // 将投影体放到接收面前 0.12 个世界单位，探针位于几何剪影之外、投影边缘之内。
    camera.setPosition(demo.cameraPosition);
    settings.filter = DirectionalShadowFilter::Hard;
    demo.caster->getTransform().setLocalPosition(viewerShadowDemoOrigin + glm::vec3(-.144f, 0.f, .12f));
    const auto clip = camera.getView(1.f).viewProjection() *
        glm::vec4(viewerShadowDemoOrigin + glm::vec3(.385f, 0.f, 0.f), 1.f);
    const int contactX = static_cast<int>(size * (.5f + .5f * clip.x / clip.w));
    const auto contact = capture();
    settings.constantBiasTexels = 8.f;
    const auto overbiased = capture();
    saveImage("contact-default", contact);
    saveImage("contact-overbiased", overbiased);
    const float contactRed = contact[(size / 2) * size + contactX].r;
    const float overbiasedRed = overbiased[(size / 2) * size + contactX].r;
    require(contactRed < .15f && overbiasedRed > .4f,
        "default bias lost the contact shadow or the excessive-bias reference did not separate");

    // 极低的常量偏置加上零斜率偏置，使错用请求 UV 导致的纹素内误差能出现在像素里。
    caster.castShadows = false;
    settings.filter = DirectionalShadowFilter::PCF5x5;
    settings.constantBiasTexels = .05f;
    settings.slopeBiasTexels = 0.f;
    float largestSelfShadow = 0.f;
    for (const float offset : {0.f, .31f, .67f}) {
        camera.setPosition(demo.cameraPosition + glm::vec3(offset * worldTexel, 0, 0));
        const auto self = capture();
        receiver.castShadows = false;
        const auto reference = capture();
        receiver.castShadows = true;
        for (int x = size / 2 - 16; x <= size / 2 + 16; ++x) {
            const auto index = (size / 2) * size + x;
            largestSelfShadow = (std::max)(largestSelfShadow, std::abs(self[index].r - reference[index].r));
        }
    }
    require(largestSelfShadow < .01f, "low-bias directional PCF compared the receiver at a different point than the texel");

    // 右侧探针在末级远裁剪面的内侧。沿接收平面的 PCF 深度增量足以让部分采样越界。
    receiver.castShadows = false;
    settings.constantBiasTexels = 0.f;
    scene.getRootChildren().front()->getTransform().setLocalScale({4.f, 4.f, 1.f});
    camera.setPosition({demo.cameraPosition.x, demo.cameraPosition.y, receiverZ + settings.maxDistance - .02f});
    const auto lastPlan = planDirectionalShadows(camera.getView(1.f), demo.light->getLight()->direction, settings, emptyQueue).cascades;
    glm::vec3 probeOrigin, probeDirection;
    require(lastPlan && camera.getView(1.f).screenRay({size - .5f, size * .5f - .5f}, {size, size}, probeOrigin, probeDirection),
        "could not locate the far clear-depth probe");
    const auto worldProbe = probeOrigin + probeDirection * ((receiverZ - probeOrigin.z) / probeDirection.z);
    const auto& lastClip = lastPlan->views[lastPlan->count - 1].clipFromWorld;
    const auto probeClip = lastClip * glm::vec4(worldProbe, 1.f);
    const float probeDepth = .5f + .5f * probeClip.z;
    const float depthAcrossTaps = std::abs(lastClip[0].z / lastClip[0].x) * 1.5f / static_cast<float>(settings.width);
    require(probeDepth > .99f && probeDepth < 1.f && probeDepth + depthAcrossTaps > 1.f,
        "the clear-depth fixture did not place PCF taps beyond the projection");
    const auto farClear = capture();
    receiver.receiveShadows = false;
    const auto farReference = capture();
    const std::size_t farIndex = (size / 2) * size + size - 1;
    require(farReference[farIndex].r > .4f && std::abs(farClear[farIndex].r - farReference[farIndex].r) < .01f,
        "a PCF tap beyond the far depth boundary shadowed an unwritten atlas tile");
    std::cout << backend << " directional quality: edge transition px " << transitionPixels[0] << '/' << transitionPixels[1]
              << '/' << transitionPixels[2] << ", moving camera edge " << edges[0] << '/' << edges[1] << '/' << edges[2]
              << ", shadow texel " << worldTexel << ", world edge span " << largest - smallest
              << ", contact red " << contactRed << " / " << overbiasedRed << ", low-bias self-shadow delta " << largestSelfShadow
              << ", far clear projected depth " << probeDepth << ", receiver red " << farClear[farIndex].r << '\n';
}

std::array<glm::vec3, 3> verifySpotShadows(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel, const char* backend) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    Scene scene("Spot shadow budget");
    const auto demo = addViewerSpotShadowDemo(scene, assets);
    require(demo.caster && demo.light, "could not create the spot shadow Viewer fixture");
    auto& red = *demo.light->getLight();
    red.color = {1.f, .05f, .05f};
    auto& second = scene.addSpotLight(demo.light->getTransform().localPosition(), red.direction, {.05f, .05f, 1.f}, red.intensity);
    require(second.getLight().has_value(), "scene spot creation did not attach a light");
    auto& blue = *second.getLight();
    blue.innerAngle = red.innerAngle;
    blue.outerAngle = red.outerAngle;
    blue.range = red.range;
    const auto input = extractRenderFrameInput(scene);
    require(input.spotLights.size() == 2 && input.pointLights.empty(), "spot extraction confused the two local light types");
    Camera camera(demo.cameraPosition);
    Renderer renderer(context, assets);
    renderer.resize(extent, extent);
    RenderFrameOptions options;
    options.localShadows.tileResolution = 128;
    const auto capture = [&](std::uint32_t budget, bool direct) {
        options.localShadows.tileBudget = budget;
        beginFrame();
        const auto frame = direct ? renderer.renderFrame(input, camera, options) : renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == 0, "spot shadow frame failed");
        return std::pair{glm::vec3(readPixel(*frame.color, extent / 2, extent / 2)), frame.localShadows};
    };
    const auto [unshadowed, noTiles] = capture(0, false);
    const auto [partlyShadowed, oneTile] = capture(1, false);
    const auto [shadowed, bothTiles] = capture(2, true);
    require(noTiles.requestedTiles == 2 && noTiles.budgetRejectedTiles == 2 && noTiles.renderedTiles == 0 &&
        noTiles.atlasExtent == glm::ivec2(0) && oneTile.requestedTiles == 2 && oneTile.budgetRejectedTiles == 1 &&
        oneTile.renderedTiles == 1 && oneTile.atlasExtent == glm::ivec2(128) &&
        bothTiles.renderedTiles == 2 && bothTiles.budgetRejectedTiles == 0 && bothTiles.atlasExtent == glm::ivec2(256),
        "spot atlas did not honor or report its tile and extent budget");
    require(unshadowed.r - partlyShadowed.r > .2f && std::abs(unshadowed.b - partlyShadowed.b) < .08f &&
        partlyShadowed.b - shadowed.b > .2f && shadowed.r < .15f && shadowed.b < .15f,
        "spot tile assignment did not preserve the unshadowed light and occlude only the intended lights");
    require(renderer.getRenderStats().visibleItems == 1 && renderer.getRenderStats().shadowItems == 1,
        "the spot fixture lost its offscreen caster");

    red.direction = {0.f, 1.f, 0.f};
    blue.direction = {0.f, 1.f, 0.f};
    const auto outsideCone = capture(0, false).first;
    require(glm::length(outsideCone - shadowed) < .03f, "the spot light illuminated outside its cone");

    blue.enabled = false;
    red.direction = {0.f, 0.f, -1.f};
    red.innerAngle = 25.f;
    red.outerAngle = 30.f;
    red.range = 30.f;
    red.color = glm::vec3(1.f);
    auto* receiverNode = scene.getRootChildren().front().get();
    auto& receiver = *receiverNode->getMeshes().front();
    auto& caster = *demo.caster->getMeshes().front();
    receiverNode->getTransform().setLocalRotation({0.f, 45.f, 0.f});
    receiver.castShadows = true;
    caster.castShadows = false;
    demo.light->getTransform().setLocalPosition(viewerShadowDemoOrigin + glm::vec3(0.f, 0.f, 1.f));
    options.localShadows.tileBudget = 1;
    const auto nearPixels = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && frame.localShadows.renderedTiles + frame.localShadows.reusedTiles == 1,
            "near spot bias frame lost its atlas");
        std::array<float, 9> pixels{};
        for (int x = -4; x <= 4; ++x) pixels[x + 4] = readPixel(*frame.color, extent / 2 + x, extent / 2).r;
        return pixels;
    };
    const auto nearShadowed = nearPixels();
    receiver.receiveShadows = false;
    const auto nearReference = nearPixels();
    float nearDifference = 0.f;
    for (std::size_t index = 0; index < nearReference.size(); ++index)
        nearDifference = (std::max)(nearDifference, std::abs(nearShadowed[index] - nearReference[index]));
    require(nearReference[4] > .3f && nearDifference < .015f,
        "a near sloped receiver shadowed itself across perspective PCF samples");

    // 灯前 20 个单位的接收面与投影体相距 0.5。镜头从侧面观察，中心探针能直接看到接收面。
    receiver.receiveShadows = true;
    receiver.castShadows = false;
    receiverNode->getTransform().setLocalRotation({0.f, 0.f, 0.f});
    demo.caster->getTransform().setLocalPosition(viewerShadowDemoOrigin + glm::vec3(0.f, 0.f, .5f));
    caster.castShadows = true;
    demo.light->getTransform().setLocalPosition(viewerShadowDemoOrigin + glm::vec3(0.f, 0.f, 20.f));
    red.intensity = 120.f;
    camera.setPosition(viewerShadowDemoOrigin + glm::vec3(2.f, 0.f, 1.3f));
    camera.setOrientation(glm::degrees(std::atan2(-1.3f, -2.f)), 0.f);
    const auto farShadowed = capture(1, false).first.r;
    caster.castShadows = false;
    const auto farLit = capture(1, false).first.r;
    require(farShadowed < .15f && farLit - farShadowed > .2f,
        "perspective shadow bias removed the distant close-contact shadow");
    std::cout << backend << " spot shadows: no budget red/blue " << unshadowed.r << '/' << unshadowed.b
              << ", one tile " << partlyShadowed.r << '/' << partlyShadowed.b
              << ", two tiles " << shadowed.r << '/' << shadowed.b << ", near slope red delta " << nearDifference
              << ", far contact red " << farShadowed << '/' << farLit << '\n';
    return {unshadowed, partlyShadowed, shadowed};
}

std::array<float, 6> verifyPointShadows(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel, const char* backend) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    Scene scene("Point shadow faces");
    const auto demo = addViewerPointShadowDemo(scene, assets);
    require(demo.caster && demo.light, "could not create the point shadow Viewer fixture");
    Renderer renderer(context, assets);
    renderer.resize(extent, extent);
    RenderFrameOptions options;
    options.localShadows.tileResolution = 128;
    const auto capture = [&](const Camera& camera, std::uint32_t budget, const RenderFrameInput* input = nullptr) {
        options.localShadows.tileBudget = budget;
        beginFrame();
        const auto frame = input ? renderer.renderFrame(*input, camera, options) : renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == 0, "point shadow frame failed");
        return std::pair{readPixel(*frame.color, extent / 2, extent / 2).r, frame.localShadows};
    };

    const Camera viewerCamera(demo.cameraPosition);
    demo.light->getLight()->castShadows = false;
    const auto [unshadowed, disabled] = capture(viewerCamera, 6);
    demo.light->getLight()->castShadows = true;
    const auto [denied, fiveTiles] = capture(viewerCamera, 5);
    const auto [shadowed, sixTiles] = capture(viewerCamera, 6);
    require(disabled.requestedTiles == 0 && disabled.renderedTiles == 0 && fiveTiles.requestedTiles == 6 &&
        fiveTiles.budgetRejectedTiles == 6 && fiveTiles.renderedTiles == 0 && sixTiles.requestedTiles == 6 &&
        sixTiles.budgetRejectedTiles == 0 && sixTiles.renderedTiles == 6 && sixTiles.atlasExtent == glm::ivec2(384),
        "point shadows were not allocated atomically under the atlas budget");
    require(std::abs(unshadowed - denied) < .015f && unshadowed - shadowed > .25f && shadowed < .15f,
        "the point light did not preserve unshadowed lighting or occlude the offscreen caster");
    require(renderer.getRenderStats().visibleItems == 1 && renderer.getRenderStats().shadowItems == 1,
        "the point fixture lost its offscreen caster");

    auto input = extractRenderFrameInput(scene);
    require(input.pointLights.size() == 1 && input.spotLights.empty(), "point extraction mixed the local light types");
    // 六面测试直接旋转提交副本，不改写从场景提取的灯光快照。
    auto rotatedLight = *input.pointLights.front();
    input.pointLights.front() = &rotatedLight;
    const auto instances = input.instances;
    const auto lightPosition = demo.light->getTransform().localPosition();
    const auto origin = viewerShadowDemoOrigin;
    const auto rotate = [](float degrees, const glm::vec3& axis) {
        return glm::rotate(glm::mat4(1.f), glm::radians(degrees), axis);
    };
    // 围绕接收面旋转整个夹具，保持光线、接收面和相机的相对关系，只改变命中的主轴面。
    const std::array<glm::mat4, 6> rotations{glm::mat4(1.f), rotate(180.f, {0, 0, 1}),
        rotate(90.f, {0, 0, 1}), rotate(-90.f, {0, 0, 1}), rotate(-90.f, {0, 1, 0}), rotate(90.f, {0, 1, 0})};
    SpotLight spot(lightPosition, viewerCamera.forward(), glm::vec3(1.f), .001f);
    input.spotLights.push_back(&spot);
    std::array<float, 6> faces{};
    for (std::size_t face = 0; face < rotations.size(); ++face) {
        const auto& rotation = rotations[face];
        const glm::mat4 worldTransform = glm::translate(glm::mat4(1.f), origin) * rotation *
            glm::translate(glm::mat4(1.f), -origin);
        for (std::size_t item = 0; item < instances.size(); ++item)
            input.instances[item].worldMatrix = worldTransform * instances[item].worldMatrix;
        rotatedLight.setPosition(glm::vec3(worldTransform * glm::vec4(lightPosition, 1.f)));
        const glm::vec3 forward = glm::mat3(rotation) * viewerCamera.forward();
        Camera camera(glm::vec3(worldTransform * glm::vec4(demo.cameraPosition, 1.f)),
            glm::mat3(rotation) * viewerCamera.worldUp(), glm::degrees(std::atan2(forward.z, forward.x)), 0.f);
        const auto [sample, stats] = capture(camera, 7, &input);
        if (stats.renderedTiles + stats.reusedTiles != 7 || stats.budgetRejectedTiles != 0 || std::abs(sample - shadowed) >= .04f)
            throw std::runtime_error("a point face or its offset after a spot tile lost the caster: " + std::to_string(face));
        faces[face] = sample;
    }

    // 光线穿过 +X 和 -Z 的交界，分别在主轴切换前、切换处和切换后检查遮挡。
    float seamMax = 0.f;
    for (const float x : {3.98f, 4.f, 4.02f}) {
        const glm::vec3 offset(-x, 0.f, 4.f);
        demo.light->getTransform().setLocalPosition(origin + offset);
        demo.caster->getTransform().setLocalPosition(origin + offset * .5f);
        seamMax = (std::max)(seamMax, capture(viewerCamera, 6).first);
    }
    require(seamMax < .15f, "point shadow face switch lost occlusion along the seam");
    std::cout << backend << " point shadows: disabled/denied/shadowed center " << unshadowed << '/' << denied << '/' << shadowed
              << ", six faces";
    for (const float sample : faces) std::cout << ' ' << sample;
    std::cout << ", seam max " << seamMax << '\n';
    return faces;
}

void verifyLocalLightUnits(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixel& readPixel, const char* backend) {
    constexpr int size = 65;
    AssetManager assets(context, ".");
    Scene scene("Local light units");
    const auto demo = addViewerPointShadowDemo(scene, assets);
    require(demo.caster && demo.light, "local light unit fixture unavailable");
    auto& point = *demo.light->getLight();
    point.castShadows = false;
    point.range = 4.f;
    Camera camera(demo.cameraPosition);
    Renderer renderer(context, assets);
    renderer.resize(size, size);
    const auto capture = [&](const RenderFrameInput* input = nullptr) {
        RenderFrameOptions options;
        options.localLighting.mode = LocalLightingMode::Fixed;
        beginFrame();
        const auto frame = input ? renderer.renderFrame(*input, camera, options) : renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == 0, "local light unit frame failed");
        return std::pair{readPixel(*frame.color, size / 2, size / 2).r, frame.localLights};
    };
    const auto place = [&](float distance) { demo.light->getTransform().setLocalPosition(viewerShadowDemoOrigin + glm::vec3(0, 0, distance)); };
    place(1.f);
    point.intensity = 0.f;
    const float ambient = capture().first;

    point.attenuationModel = LocalLightAttenuationModel::InverseSquare;
    point.intensity = 4.f;
    require(extractRenderFrameInput(scene).pointLights.at(0)->attenuationModel() == LocalLightAttenuationModel::InverseSquare,
        "candela mode did not enable inverse-square falloff");
    const float oneMeter = capture().first - ambient;
    place(2.f);
    const float distant = capture().first - ambient;
    place(3.5f);
    const float nearEdge = capture().first - ambient;
    place(4.f);
    const float atLimit = capture().first - ambient;
    place(5.f);
    const float beyond = capture().first - ambient;

    const auto fadeSquared = [](float distance) {
        const float fraction = distance / 4.f;
        const float fade = 1.f - fraction * fraction * fraction * fraction;
        return fade * fade;
    };
    // 奇数尺寸的中心像素沿灯和相机的共同轴，BRDF 相同，因此可以用解析光强比检验衰减。
    require(oneMeter > .5f && std::abs(distant / oneMeter - fadeSquared(2.f) / (4.f * fadeSquared(1.f))) < .015f &&
        std::abs(nearEdge / oneMeter - fadeSquared(3.5f) / (3.5f * 3.5f * fadeSquared(1.f))) < .006f &&
        std::abs(atLimit) < .002f && std::abs(beyond) < .002f, "inverse-square falloff or range fade differed from the CPU reference");
    place(2.f);
    point.enabled = false;
    require(std::abs(capture().first - ambient) < .002f, "turning off a candela light retained illumination");
    point.enabled = true;
    require(std::abs(capture().first - ambient - distant) < .01f, "turning on a candela light did not restore its intensity");
    point.attenuationModel = LocalLightAttenuationModel::Legacy;
    point.attenuation = {2.f, .5f, .5f};
    const float legacy = capture().first - ambient;
    // d=2 时旧分母为 2+.5×2+.5×4=5，坎德拉分母为 4。
    require(extractRenderFrameInput(scene).pointLights.at(0)->attenuationModel() == LocalLightAttenuationModel::Legacy &&
        std::abs(legacy / distant - .8f) < .02f,
        "legacy polynomial coefficients did not retain their attenuation");
    point.range = std::numeric_limits<float>::infinity();
    const float legacyUnlimited = capture().first - ambient;
    require(std::abs(legacyUnlimited * fadeSquared(2.f) - legacy) < .01f,
        "the legacy point light lost its unbounded range compatibility");
    point.range = 4.f;

    auto input = extractRenderFrameInput(scene);
    const auto* extractedPoint = input.pointLights.at(0);
    SpotLight spot(extractedPoint->getPosition(), {0, 0, -1}, glm::vec3(1.f), 0.f);
    spot.castShadows = false;
    spot.setRange(4.f);
    spot.setIntensityCandela(4.f);
    input.pointLights.clear();
    input.spotLights = {&spot};
    const float spotCenter = capture(&input).first - ambient;
    require(std::abs(spotCenter - distant) < .01f, "the candela spot on its axis differed from the equivalent point light");

    PointLight dark(extractedPoint->getPosition(), glm::vec3(1.f), 0.f);
    SpotLight away(extractedPoint->getPosition(), {0, 0, 1}, glm::vec3(1.f), 4.f);
    away.castShadows = false;
    input.pointLights.assign(8, &dark);
    input.pointLights.insert(input.pointLights.begin(), nullptr);
    input.pointLights.push_back(extractedPoint);
    input.spotLights.assign(8, &away);
    input.spotLights.push_back(&spot);
    const auto [limited, stats] = capture(&input);
    require(stats.clippedPointLights == 1 && stats.clippedSpotLights == 1 && std::abs(limited - ambient) < .002f,
        "the fixed forward arrays did not report or preserve their original cutoff");
    std::cout << backend << " local light linear red above ambient: 1m/2m/3.5m " << oneMeter << '/' << distant << '/' << nearEdge
              << ", 4m/5m " << atLimit << '/' << beyond << ", legacy 2m " << legacy << ", spot 2m " << spotCenter
              << ", clipped point/spot " << stats.clippedPointLights << '/' << stats.clippedSpotLights << '\n';
}

void verifyDeformedLocalShadowCache(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel, const char* backend) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    Scene scene("deformed local shadow");
    const auto demo = addViewerPointShadowDemo(scene, assets);
    require(demo.caster && demo.light, "could not create deformed shadow fixture");
    const auto position = demo.light->getTransform().localPosition();
    auto& spot = scene.addSpotLight(position, viewerShadowDemoOrigin - position, glm::vec3(1.f), 8.f);
    spot.getLight()->range = demo.light->getLight()->range;
    auto input = extractRenderFrameInput(scene);
    const auto caster = std::find_if(input.instances.begin(), input.instances.end(), [&](const auto& value) {
        return value.key && value.key->node == demo.caster->getId();
    });
    require(caster != input.instances.end() && !demo.caster->getMeshes().empty(),
        "could not locate the shadow caster draw");
    const auto& originalGeometry = demo.caster->getMeshes()[0]->geometryAsset();
    require(bool(originalGeometry), "could not locate the source caster mesh");
    auto mesh = std::make_shared<MeshAsset>(*originalGeometry);
    auto deformation = std::make_shared<MeshDeformation>();
    deformation->joints = {{0, glm::mat4(1.f)}};
    deformation->morphTargets.resize(1);
    const auto localLift = glm::inverse(glm::mat3(caster->worldMatrix)) * glm::vec3(0, 3, 0);
    deformation->morphTargets[0].positionDeltas.assign(mesh->vertices.size(), localLift);
    mesh->deformation = deformation;
    mesh->hasSkin = true;
    for (auto& vertex : mesh->vertices) vertex.weights[0] = 255;
    mesh->resource = mesh_test::upload(assets, "tests:deformed-shadow-caster", *mesh);
    require(bool(mesh->resource), "could not upload the deformed caster");
    caster->meshResource = mesh->resource;
    const auto moved = glm::translate(glm::mat4(1.f), localLift);
    const Camera camera(demo.cameraPosition);
    Renderer renderer(context, assets);
    RenderFrameOptions options;
    options.localShadows.tileResolution = 128;
    options.localShadows.tileBudget = 7;
    const auto capture = [&](const char* step, const glm::mat4& joint, float morph) {
        caster->deformation = std::make_shared<const MeshDeformationFrame>(MeshDeformationFrame{mesh, MeshPose{{joint}, {morph}}});
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        endFrame();
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == 0, "deformed local shadow frame failed");
        const auto red = readPixel(*frame.color, extent / 2, extent / 2).r;
        const auto stats = frame.localShadows;
        std::cout << backend << " deformed shadow " << step << ": drawn/reused " << stats.renderedTiles << '/'
            << stats.reusedTiles << ", center red " << red << '\n';
        return std::pair{red, stats};
    };

    const glm::mat4 bind(1.f);
    const auto [rest, cold] = capture("rest", bind, 0.f);
    const auto [restAgain, warm] = capture("rest warm", bind, 0.f);
    require(cold.renderedTiles == 7 && warm.reusedTiles == 7 && rest < .15f && std::abs(restAgain - rest) < .015f,
        "an unchanged deformed caster did not retain its submitted atlas");
    const auto checkLitChange = [&](const auto& stats, float red) {
        require(stats.renderedTiles > 0 && stats.reusedTiles > 0 && stats.renderedTiles + stats.reusedTiles == 7 &&
            red - rest > .3f, "a purely local pose change left stale depth or invalidated unrelated tiles");
    };
    const auto [boneLight, boneStats] = capture("joint moved", moved, 0.f);
    checkLitChange(boneStats, boneLight);
    const auto [boneAgain, boneWarm] = capture("joint paused", moved, 0.f);
    require(boneWarm.reusedTiles == 7 && std::abs(boneAgain - boneLight) < .015f, "paused joint invalidated its shadow");
    const auto [back, reset] = capture("joint restored", bind, 0.f);
    require(reset.renderedTiles > 0 && std::abs(back - rest) < .015f, "restoring the joint did not restore its shadow");
    const auto [morphLight, morphStats] = capture("morph moved", bind, 1.f);
    checkLitChange(morphStats, morphLight);
    const auto [morphAgain, morphWarm] = capture("morph paused", bind, 1.f);
    require(morphWarm.reusedTiles == 7 && std::abs(morphAgain - morphLight) < .015f, "paused morph invalidated its shadow");
}

void verifyLocalShadowCache(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixel& readPixel, const char* backend, ShadowTestOpenGLContext* faultContext = nullptr) {
    context.windowsWidth = context.windowsHeight = extent;
    shader_test::IncludeSources files(backend);
    AssetManager assets(context, ".");
    // 保留正常内建阶段注册。热重载使用临时副本，避免篡改并行测试或 Viewer 的资源。
    std::filesystem::create_directory(files.root / "resources");
    std::filesystem::copy(assets.resolvePath("resources/shaders"), files.root / "resources/shaders",
        std::filesystem::copy_options::recursive);
    auto& library = assets.getShaderLibrary();
    library.setRootPath(files.root.generic_string());
    Scene scene("Local shadow cache");
    const auto demo = addViewerPointShadowDemo(scene, assets);
    require(demo.caster && demo.light, "could not create the point shadow cache fixture");
    const auto lightPosition = demo.light->getTransform().localPosition();
    auto& spot = *scene.addSpotLight(lightPosition, viewerShadowDemoOrigin - lightPosition, glm::vec3(1.f), 8.f).getLight();
    spot.range = demo.light->getLight()->range;
    auto& transform = demo.caster->getTransform();
    auto& caster = *demo.caster->getMeshes().front();
    const auto casterPosition = transform.localPosition();
    Camera camera(demo.cameraPosition);
    Renderer renderer(context, assets);
    renderer.resize(extent, extent);
    RenderFrameOptions options;
    options.localShadows.tileResolution = 128;
    options.localShadows.tileBudget = 7;
    const auto capture = [&](const char* step, unsigned int failures = 0, const FrameCallback& beforeRender = {}) {
        beginFrame();
        if (beforeRender) beforeRender();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == failures, "local shadow cache frame failed");
        const auto red = readPixel(*frame.color, extent / 2, extent / 2).r;
        const auto stats = frame.localShadows;
        std::cout << backend << " local cache " << step << ": drawn/reused " << stats.renderedTiles << '/' << stats.reusedTiles
                  << ", rejected " << stats.budgetRejectedTiles << ", center red " << red << '\n';
        return std::pair{red, stats};
    };

    const auto [first, cold] = capture("cold");
    const auto [again, warm] = capture("warm");
    require(cold.renderedTiles == 7 && cold.reusedTiles == 0 && warm.renderedTiles == 0 && warm.reusedTiles == 7 &&
        first < .15f && std::abs(first - again) < .015f, "a static scene did not reuse its complete local atlas");
    camera.setPosition(demo.cameraPosition + glm::vec3(.025f, 0, 0));
    const auto [panned, cameraOnly] = capture("camera-only");
    require(cameraOnly.renderedTiles == 0 && cameraOnly.reusedTiles == 7 && std::abs(panned - first) < .015f,
        "camera motion invalidated the local shadow maps");

    // 投影体横跨点光的 +X、-Z 两面，并落在聚光锥内。换段或换版本只应重绘这三块。
    const auto checkCaster = [&](const char* step, unsigned drawn) {
        const auto [red, stats] = capture(step);
        require(stats.renderedTiles == drawn && stats.reusedTiles == 7 - drawn,
            "changing a caster range or revision reused stale depth or invalidated unrelated tiles");
        return red;
    };
    // 摄像机向上平移后，中心像素到光源的连线穿过四边形左上半边，只命中第二个三角形。
    const auto pannedPosition = camera.position();
    camera.setPosition(demo.cameraPosition + glm::vec3(0, .7f, 0));
    const auto full = checkCaster("full caster", 0);
    caster.range = MeshRange{0, 3};
    const auto lower = checkCaster("first triangle", 3);
    caster.range = MeshRange{3, 3};
    const auto upper = checkCaster("second triangle", 3);
    require(full < .15f && lower - full > .3f && std::abs(upper - full) < .015f,
        "shadow depth did not follow the caster index range");
    ++caster.geometryRevision;
    const auto revised = checkCaster("geometry revision", 3);
    const auto cached = checkCaster("geometry revision warm", 0);
    require(std::abs(revised - upper) < .015f && std::abs(cached - upper) < .015f,
        "unchanged caster vertices produced different depth after a revision change");
    caster.range.reset();
    camera.setPosition(pannedPosition);
    require(std::abs(checkCaster("full caster restored", 3) - panned) < .015f,
        "restoring the complete caster did not restore its shadow");

    spot.direction = glm::normalize(spot.direction) + glm::vec3(0, .06f, 0);
    const auto [spotMoved, spotOnly] = capture("spot-only");
    require(spotOnly.renderedTiles == 1 && spotOnly.reusedTiles == 6 && std::abs(spotMoved - first) < .015f,
        "a spot orientation update disturbed the point tiles");

    transform.setLocalPosition(casterPosition + glm::vec3(0, 3.f, 0));
    const auto [lit, casterMoved] = capture("caster moved");
    require(casterMoved.renderedTiles > 0 && casterMoved.reusedTiles > 0 &&
        casterMoved.renderedTiles + casterMoved.reusedTiles == 7 && lit - first > .3f,
        "a moved caster invalidated unrelated tiles or left stale depth behind");
    transform.setLocalPosition(casterPosition);
    transform.setLocalScale({-1.f, 1.f, 1.f});
    const auto [mirrored, negativeScale] = capture("caster mirrored");
    require(negativeScale.reusedTiles > 0 && mirrored < .15f, "a mirrored caster lost its local shadow");

    auto& mask = caster.ensureMaterialInstance().overrides;
    require(mask.set("alphaMode", MaterialAlphaMode::Mask), "failed to set alphaMode");
    require(mask.set("doubleSided", true), "failed to set doubleSided");
    require(mask.set("opacity", .25f), "failed to set opacity");
    const auto [masked, maskEdited] = capture("mask discards");
    require(maskEdited.renderedTiles > 0 && maskEdited.reusedTiles > 0 && masked - mirrored > .3f,
        "editing the masked material did not remove cached caster depth");
    require(mask.set("alphaCutoff", .1f), "failed to set alphaCutoff");
    const auto [opaqueMask, maskRestored] = capture("mask casts");
    require(maskRestored.renderedTiles > 0 && maskRestored.reusedTiles > 0 && opaqueMask < .15f,
        "the new cutoff did not replace cached depth");

    options.localShadows.tileBudget = 6;
    const auto [onlySpot, limited] = capture("budget reduced");
    require(limited.renderedTiles == 0 && limited.reusedTiles == 1 && limited.budgetRejectedTiles == 6 &&
        onlySpot - opaqueMask > .2f, "the budget exposed old point depth or invalidated the preserved spot tile");
    options.localShadows.tileBudget = 7;
    require(capture("budget restored").first < .15f, "restored budget did not restore point shadowing");

    if (faultContext) {
        demo.light->getTransform().setLocalPosition(lightPosition + glm::vec3(0, .1f, 0));
        faultContext->failLocalShadowTile = 2;
        const auto [fallback, failed] = capture("second tile failed", 1);
        require(faultContext->failLocalShadowTile == 0 && failed.renderedTiles == 0 && failed.reusedTiles == 0 &&
            failed.atlasExtent == glm::ivec2(0) && fallback - first > .3f, "partial atlas failure published stale depth");
        const auto [restored, retry] = capture("retry after failure");
        require(retry.renderedTiles == 7 && retry.reusedTiles == 0 && restored < .15f,
            "a failed atlas update did not force a complete retry");
    }

    options.localShadows.tileResolution = 96;
    if (context.backend() == RenderBackend::Vulkan) {
        beginFrame();
        const auto firstRecording = renderer.renderFrame(scene, camera, options);
        const auto secondRecording = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(firstRecording.color && secondRecording.color && firstRecording.localShadows.renderedTiles == 7 &&
            secondRecording.localShadows.renderedTiles == 7 && secondRecording.localShadows.reusedTiles == 0,
            "an unsubmitted Vulkan recording was reused as completed atlas content");
        std::cout << backend << " local cache unsubmitted double recording: 7 drawn in each render\n";
    } else {
        require(capture("atlas resized").second.renderedTiles == 7, "a new atlas allocation was treated as initialized");
    }
    const auto [resizedColor, resizedWarm] = capture("resized warm");
    require(resizedWarm.atlasExtent == glm::ivec2(288) && resizedWarm.reusedTiles == 7 && resizedColor < .15f,
        "the resized submitted atlas was not reused");

    TextureDesc textureDesc;
    textureDesc.width = textureDesc.height = 1;
    textureDesc.format = TextureFormat::RGBA8_UNorm;
    textureDesc.usage = TextureUsage::Sampled | TextureUsage::ColorAttachment;
    const std::shared_ptr<Texture2D> writableMask(context.createTexture2D(textureDesc));
    require(writableMask != nullptr, "could not allocate a writable shadow mask");
    require(mask.set("map.baseColor", writableMask), "mask edit rejected");
    FrameBufferInfo maskBuffer;
    maskBuffer.colorAttachments.emplace_back().texture = writableMask.get();
    const auto writeMask = [&](float alpha) {
        maskBuffer.colorAttachments.front().clearColor = {1, 1, 1, alpha};
        require(context.beginRendering(maskBuffer), "could not write a shadow mask");
        context.endRendering();
    };
    const auto [transparentMask, writableFirst] = capture("writable mask transparent", 0, [&] { writeMask(0.f); });
    const auto [solidMask, writableChanged] = capture("writable mask solid", 0, [&] { writeMask(1.f); });
    require(writableFirst.renderedTiles > 0 && writableFirst.reusedTiles > 0 && writableChanged.renderedTiles > 0 &&
        writableChanged.reusedTiles > 0 && transparentMask - solidMask > .3f && solidMask < .15f,
        "a writable mask with the same texture identity recycled stale atlas depth");
    // 只读遮罩可被缓存。按 U 坐标切换透明和实心纹素，唯一变化的缓存输入是 UV 偏移。
    textureDesc.usage = TextureUsage::Sampled;
    textureDesc.width = 2;
    textureDesc.sampler.magFilter = textureDesc.sampler.minFilter = TexelFilter::Nearest;
    const unsigned char alpha[] = {255,255,255,0, 255,255,255,255};
    const TextureUpload2D alphaUpload{alpha, sizeof(alpha)};
    const MaterialTexture staticMask(context.createTexture2D(textureDesc, &alphaUpload));
    MaterialUV maskUV;
    maskUV.scale = glm::vec2(0);
    maskUV.offset = {.25f, .5f};
    require(staticMask && mask.set("map.baseColor", staticMask) && mask.set("uv.baseColor", maskUV),
        "static mask setup failed");
    const auto openMask = capture("static mask hole").first;
    require(capture("static mask warm").second.reusedTiles == 7, "static mask was not cached");
    maskUV.offset.x = .75f;
    require(mask.set("uv.baseColor", maskUV), "static mask offset rejected");
    const auto [closedMask, shifted] = capture("static mask shifted");
    require(openMask - closedMask > .3f && shifted.renderedTiles > 0 && shifted.reusedTiles > 0,
        "UV edit did not invalidate cached shadow depth");
    require(mask.reset("uv.baseColor") && mask.set("map.baseColor", MaterialTexture{}), "mask clear rejected");
    capture("standard shader warm-up");
    const auto [beforeReplace, certified] = capture("standard shader fully reused");
    require(certified.reusedTiles == 7 && beforeReplace < .15f, "depth replacement fixture did not start with a warm cache");

    const auto shader = library.getPassStrict(ShaderHandle(ShaderLibrary::DepthOnlyShaderName()), ShaderPassType::Shadow);
    require(shader && library.standardShadowRevision(*shader) == shader->programRevision() && shader->programRevision() != 0,
        "could not locate the cached standard depth program");
    const auto oldRevision = shader->programRevision();
    const auto libraryReloads = library.getStats().successfulReloads;
    // 宿主直接发布的程序改用材质颜色裁剪，颜色未进入内建深度输入的缓存键。
    constexpr auto vertex = R"(#version 330 core
layout(location = 0) in vec3 position;
uniform mat4 lightSpaceMatrix;
uniform mat4 model;
void main() { gl_Position = lightSpaceMatrix * model * vec4(position, 1.0); }
)";
    constexpr auto fragment = R"(#version 330 core
uniform vec3 diffuseColor;
void main() { if (diffuseColor.r < 0.5) discard; }
)";
    require(shader->compileAndReplace(vertex, fragment) && shader->programRevision() > oldRevision &&
        library.getStats().successfulReloads == libraryReloads && library.standardShadowRevision(*shader) == 0,
        "direct depth replacement did not change its program revision independently of the library");
    const auto [replaced, directProgram] = capture("direct shader discards");
    auto color = caster.resolvedMaterial().diffuseColor;
    color.r = .8f;
    require(mask.set("baseColor", color), "color edit rejected");
    const auto [recolored, customInputs] = capture("direct shader casts after color edit");
    require(directProgram.renderedTiles == 7 && directProgram.reusedTiles == 0 && customInputs.renderedTiles == 7 &&
        customInputs.reusedTiles == 0 && replaced - recolored > .3f && recolored < .15f,
        "a directly replaced shader or its custom depth inputs reused stale cached depth");

    const auto customRevision = shader->programRevision();
    library.updateHotReload(true);
    require(shader->programRevision() > customRevision && library.standardShadowRevision(*shader) == shader->programRevision(),
        "publishing the standard shader did not restore its depth input contract");
    const auto [restoredColor, reloaded] = capture("standard shader republished");
    const auto [reusedColor, reloadedWarm] = capture("republished shader reused");
    require(reloaded.renderedTiles == 7 && reloadedWarm.reusedTiles == 7 && restoredColor < .15f &&
        std::abs(reusedColor - restoredColor) < .015f, "standard shader publication did not rebuild then reuse its atlas");

    constexpr auto fragmentPath = "resources/shaders/depth_only.frag";
    const auto standardFragment = shader_source::expandIncludes(files.root / fragmentPath);
    require(standardFragment.loaded, "the shadow fragment source was not available in the test asset root");
    color.r = .2f;
    require(mask.set("baseColor", color), "color edit rejected");
    const auto standardRevision = shader->programRevision();
    files.write(fragmentPath, fragment);
    library.updateHotReload(true);
    require(shader->programRevision() > standardRevision && library.standardShadowRevision(*shader) == 0,
        "a file reload with different depth inputs retained standard cache eligibility");
    const auto [fileTransparent, changedFile] = capture("file shader discards");
    color.r = .8f;
    require(mask.set("baseColor", color), "color edit rejected");
    const auto [fileSolid, editedAfterReload] = capture("file shader casts after color edit");
    require(changedFile.renderedTiles == 7 && editedAfterReload.renderedTiles == 7 && editedAfterReload.reusedTiles == 0 &&
        fileTransparent - fileSolid > .3f && fileSolid < .15f, "file reload cached depth from untracked material inputs");

    files.write(fragmentPath, standardFragment.text);
    library.updateHotReload(true);
    require(library.standardShadowRevision(*shader) == shader->programRevision(),
        "restored source did not regain standard cache eligibility");
    const auto rebuiltFile = capture("restored file rebuilt");
    const auto reusedFile = capture("restored file reused");
    require(rebuiltFile.second.renderedTiles == 7 && reusedFile.second.reusedTiles == 7,
        "restoring the standard source did not recover atlas caching");
}

std::array<Sample, 3> capture(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    std::optional<Scene> sceneOwner(std::in_place, "GPU backend comparison");
    auto& scene = *sceneOwner;
    scene.createModel("tests/fixtures/packed.gltf", assets);
    require(!scene.getMeshNodes().empty(), "packed PBR fixture did not load");
    scene.addDirectionalLight(glm::vec3(0.0f, -.4f, -1.0f), glm::vec3(1.0f), 2.0f);
    scene.addPointLight(glm::vec3(-.3f, .4f, 1.5f), glm::vec3(.4f, .8f, .6f), .5f);
    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    auto& transform = scene.getRootChildren().front()->getTransform();
    RenderFrameOptions options;
    options.clearColor = glm::vec4(.03f, .07f, .11f, 1.0f);
    options.display.enabled = true;
    std::array<Sample, 3> samples;
    for (std::size_t index = 0; index < samples.size(); ++index) {
        transform.setLocalScale(glm::vec3(index == 1 ? -1.0f : 1.0f, 1.f, 1.f));
        transform.setLocalPosition(glm::vec3(index == 2 ? 30.0f : 0.0f, 0.f, 0.f));
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        require(frame.color && frame.displayColor, "renderer did not write HDR and display colors");
        endFrame();
        auto& sample = samples[index];
        sample.color = readPixel(*frame.color, extent / 2, extent / 2);
        sample.displayColor = readPixel(*frame.displayColor, extent / 2, extent / 2);
        const auto mapped = glm::vec3(1.0f) - glm::exp(-glm::vec3(sample.color) * options.display.exposure);
        require(glm::length(sample.displayColor - glm::vec4(mapped, 1.0f)) < .001f,
            "display output was not the expected tone-mapped linear color");
        sample.visible = renderer.getRenderStats().visibleItems;
        sample.picked = scene.pickObject(frame.view, glm::vec2(extent / 2), glm::vec2(extent)) != nullptr;
        if (index < 2) {
            require(sample.visible > 0 && sample.picked, "asset was not visible and selectable");
            require(glm::length(sample.color - options.clearColor) > .025f, "asset did not cover the sampled pixel");
        }
        else {
            require(sample.visible == 0 && !sample.picked && glm::length(sample.color - options.clearColor) < 1e-5f,
                "culled fixture affected the frame or picking");
        }
    }
    // 渲染前提取应能看到父节点尚未传播的修改。后续编辑场景时，已提取的值仍保留原值。
    transform.setLocalPosition(glm::vec3(0.0f, 0.f, 0.f));
    auto extracted = extractRenderFrameInput(scene);
    require(extracted.historyKey == scene.getInstanceId() && extracted.directionalLight &&
        extracted.directionalLight->getIntensity() == 2.f && extracted.pointLights.size() == 1 &&
        extracted.pointLights.front()->getPosition() == glm::vec3(-.3f, .4f, 1.5f) &&
        extracted.lightLifetime && extracted.lightLifetime->size() == 2,
        "scene extraction lost world identity or lights");
    require(!extracted.instances.empty() && extracted.instances.front().meshResource == scene.getMeshNodes().front()->getMeshes().front()->geometryAsset()->resource,
        "scene extraction lost shared geometry");
    const auto originalWorld = extracted.instances.front().worldMatrix;
    transform.setLocalPosition(glm::vec3(30.f, 0.f, 0.f));
    {
        const auto moved = extractRenderFrameInput(scene);
        require(moved.instances.size() == extracted.instances.size() &&
            std::abs(moved.instances.front().worldMatrix[3].x - originalWorld[3].x - 30.f) < 1e-5f &&
            extracted.instances.front().worldMatrix == originalWorld, "scene extraction did not copy current world transforms");
    }
    scene.getRootChildren().front()->setVisible(false);
    require(extractRenderFrameInput(scene).instances.empty(), "hidden parent submitted mesh instances");
    const std::weak_ptr<const LightCollection> lights = extracted.lightLifetime;
    auto saved = extracted;
    extracted = {};
    sceneOwner.reset();
    require(!lights.expired(), "scene destruction released lights still referenced by a copied input");
    beginFrame();
    const auto direct = renderer.renderFrame(saved, camera, options);
    endFrame();
    require(direct.color && glm::length(readPixel(*direct.color, extent / 2, extent / 2) - samples.front().color) < .001f,
        "submitting the extracted input differed from rendering the visible scene");
    saved = {};
    require(lights.expired(), "light collection survived its final scene input");
    return samples;
}

void verifyUploadRetirement(VulkanRenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame) {
    int queries = 0;
    const auto status = waitForUploadRetirement([] { return VK_ERROR_OUT_OF_HOST_MEMORY; },
        [&] { return ++queries == 1 ? VK_NOT_READY : VK_SUCCESS; });
    require(status == VK_SUCCESS && queries == 2, "failed wait permitted premature retirement");
    require(waitForUploadRetirement([] { return VK_ERROR_DEVICE_LOST; }, [&] { ++queries; return VK_SUCCESS; })
        == VK_ERROR_DEVICE_LOST && queries == 2, "lost device reported success");

    beginFrame();
    endFrame();
    // 保持已提交帧，不开启下一帧，也不调用读回或全局等待。
    TextureDesc desc;
    desc.width = desc.height = 4;
    desc.sampler.mipmapMode = MipmapMode::Linear;
    std::array<unsigned char, 64> pixels{};
    require(!context.submitTexture(desc, {pixels.data(), pixels.size() - 1}) &&
        context.uploadStagingBytes() == 0, "short upload was accepted or leaked staging");
    for (int batch = 0; batch < 4; ++batch) {
        auto task = context.submitTexture(desc, {pixels.data(), pixels.size()});
        require(task && context.uploadStagingBytes() == pixels.size(), "missing active staging");
        if (batch % 2) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (!task->ready() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
            require(task->ready(), "independent upload timed out");
        }
        task.reset();
        require(context.uploadStagingBytes() == 0, "staging retirement waited for next frame");
    }
}

void verifyBudgetedModel(RenderContext& context) {
    AssetManager assets(context, ".");
    ModelLoadQueue queue(assets, 1);
    const ModelSource source{"tests/fixtures/packed.gltf"};
    const auto first = queue.request(source, 1).value();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    const auto next = [&] {
        require(std::chrono::steady_clock::now() < deadline, "budgeted model timed out");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        auto event = queue.poll({1, 1000.0});
        const auto& frame = queue.lastFrame();
        require(frame.submittedCount <= 1 && frame.oversized == frame.submittedCount &&
            frame.queueDepth == queue.pending(), "oversized resource shared budget");
        return event;
    };
    while (!queue.lastFrame().submittedCount) require(!next(), "published before cancellation");
    require(queue.cancel(first), "failed to cancel split upload");
    std::optional<ModelCompletion> event;
    while (!(event = next())) {}
    require(event->status == ModelStatus::Cancelled && !assets.getMeshResourceStats().uploadCount &&
        !queue.lastFrame().inFlightBytes, "cancelled split upload leaked or published");
    require(queue.request(source, 2).has_value(), "retry rejected");
    std::size_t submitted = 0, retired = 0;
    do {
        event = next();
        submitted += queue.lastFrame().submittedCount;
        retired += queue.lastFrame().retiredBytes;
    } while (!event);
    require(submitted == 3 && event->status == ModelStatus::Ready && event->model &&
        assets.loadModelAsset(source) == event->model && !queue.lastFrame().inFlightBytes &&
        retired == (context.backend() == RenderBackend::Vulkan ? 8u : 0u), "budgeted publication mismatch");
}

void verifyTextureSubmission(RenderContext& context, const ReadPixel& readPixel) {
    TextureDesc desc;
    desc.debugName = "upload/independent";
    desc.width = desc.height = 4;
    desc.usage = TextureUsage::Sampled | TextureUsage::ColorAttachment;
    desc.sampler.mipmapMode = MipmapMode::Linear;
    std::array<unsigned char, 64> pixels{};
    pixels.fill(127);
    TextureUpload2D data{pixels.data(), pixels.size()};
    auto first = context.submitTexture(desc, data);
    auto second = context.submitTexture(desc, data);
    require(first && second && first->stagingBytes() ==
        (context.backend() == RenderBackend::Vulkan ? pixels.size() : 0), "wrong texture staging ownership");
    // 客户端内存可立即覆盖。提前放弃第二次提交不能破坏第一次提交。
    pixels.fill(0);
    second.reset();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!first->ready() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    auto texture = first->take();
    require(texture && !first->take(), "texture submission did not transfer exactly once");
    first.reset();
    const auto value = readPixel(*texture, 2, 2);
    require(std::abs(value.r - 127.f / 255.f) < .005f, "submitted texture lost initial pixels");
}

std::array<glm::vec4, 3> captureDirect(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    context.windowsWidth = context.windowsHeight = extent;
    verifyTextureSubmission(context, readPixel);
    verifyBudgetedModel(context);
    AssetManager assets(context, ".");
    const auto model = assets.loadModelAsset("tests/fixtures/packed.gltf");
    require(model && !model->meshes.empty(), "host could not prepare the model asset");
    const auto& mesh = *model->meshes.front();
    DirectionLight sun(glm::vec3(0.0f, -.4f, -1.0f), glm::vec3(1.0f), 2.0f);
    PointLight unlit(glm::vec3(0.f), glm::vec3(1.f), 0.f);
    PointLight lamp(glm::vec3(-.3f, .4f, 1.5f), glm::vec3(.4f, .8f, .6f), 2.f);
    RenderFrameInput input;
    input.directionalLight = &sun;
    input.pointLights.assign(7, &unlit);
    input.pointLights.push_back(&lamp);
    input.instances.emplace_back();
    auto& instance = input.instances.back();
    instance.meshResource = mesh.resource;
    instance.materialAsset = mesh.material;
    instance.localBounds = mesh.localBounds;
    instance.supportsNormalMapping = mesh.hasTexCoords && mesh.hasTangents;

    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.clearColor = glm::vec4(.03f, .07f, .11f, 1.0f);
    std::array<glm::vec4, 3> pixels;
    for (std::size_t index = 0; index < pixels.size(); ++index) {
        const bool culled = index == 2;
        instance.worldMatrix[3].x = culled ? 30.f : 0.f;
        lamp.setIntensity(index == 0 ? 0.f : 2.f);
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        require(frame.color != nullptr, "host submission did not produce a frame");
        endFrame();
        pixels[index] = readPixel(*frame.color, extent / 2, extent / 2);
        const auto& stats = renderer.getRenderStats();
        require(stats.submittedItems == 1 && stats.shadowItems == 1, "host submission lost its geometry or shadow candidate");
        require(stats.visibleItems == (culled ? 0 : 1), "host transform did not control culling");
    }
    require(glm::length(pixels[0] - options.clearColor) > .025f, "host geometry did not cover the sampled pixel");
    require(glm::length(glm::vec3(pixels[1] - pixels[0])) > .025f,
        "the eighth point light did not illuminate the host geometry");
    require(glm::length(pixels[2] - options.clearColor) < 1e-5f, "culled host geometry affected the frame");
    return pixels;
}

using FxaaSamples = std::vector<std::array<glm::vec4, 6>>;

FxaaSamples captureFxaa(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel, bool includeLowQuality = false) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    const auto input = display_tests::createEdgeScene(assets);
    require(input.instances.front().meshResource != nullptr, "backend could not upload the FXAA fixture");
    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.display.enabled = true;
    options.clearColor = glm::vec4(.025f, .025f, .025f, 1.0f);
    const glm::ivec2 coordinates[] = {{2, 2}, {14, 24}, {22, 32}, {23, 32}, {46, 32}, {47, 32}};
    FxaaSamples samples(includeLowQuality ? 3u : 2u);
    for (std::size_t mode = 0; mode < samples.size(); ++mode) {
        options.display.antiAliasing = mode == 0 ? DisplayAntiAliasing::None : DisplayAntiAliasing::FXAA;
        if (mode == 2) options.display.fxaaQuality = FxaaQuality::Low;
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        require(frame.displayColor != nullptr, "backend did not produce a display frame");
        endFrame();
        for (std::size_t i = 0; i < samples[mode].size(); ++i) {
            samples[mode][i] = readPixel(*frame.displayColor, coordinates[i].x, coordinates[i].y);
        }
    }
    require(samples[0][0] == samples[1][0] && samples[0][1] == samples[1][1],
        "FXAA changed the sampled flat colors");
    require(glm::length(samples[0][2] - samples[1][2]) > .02f ||
        glm::length(samples[0][3] - samples[1][3]) > .02f, "FXAA did not smooth the sampled diagonal edge");
    if (includeLowQuality) {
        require(samples[0][0] == samples[2][0] && samples[0][1] == samples[2][1],
            "FXAA Low changed the sampled flat colors");
        float edgeChange = 0.f;
        float qualityDifference = 0.f;
        // 最后四个探针分别位于三角形斜边和细杆边缘。
        for (std::size_t i = 2; i < samples[0].size(); ++i) {
            edgeChange = (std::max)(edgeChange, glm::length(glm::vec3(samples[0][i] - samples[2][i])));
            qualityDifference = (std::max)(qualityDifference, glm::length(glm::vec3(samples[1][i] - samples[2][i])));
        }
        std::cout << "FXAA Low maximum edge change=" << edgeChange << ", difference to High=" << qualityDifference << '\n';
        require(edgeChange > .02f && qualityDifference > .02f, "FXAA quality did not change the sampled edge response");
    }
    return samples;
}

void requireFxaaParity(const FxaaSamples& gl, const FxaaSamples& vulkan) {
    require(gl.size() == vulkan.size(), "FXAA fixtures used different modes");
    for (std::size_t mode = 0; mode < gl.size(); ++mode) {
        for (std::size_t i = 0; i < gl[mode].size(); ++i) {
            require(glm::length(gl[mode][i] - vulkan[mode][i]) < .025f, "FXAA fixture differed between OpenGL and Vulkan");
        }
    }
}

static std::array<glm::vec3, 4> verifySmaa(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    const auto input = display_tests::createEdgeScene(assets);
    require(input.instances.front().meshResource != nullptr, "backend could not upload the SMAA fixture");
    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.display.enabled = true;
    options.clearColor = glm::vec4(.025f, .025f, .025f, 1.f);

    constexpr int first = 18, last = 51, row = 32;
    using Samples = std::array<glm::vec3, last - first + 1>;
    const auto sample = [&](Samples& rowSamples) {
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        endFrame();
        require(frame.displayColor, "missing SMAA display output");
        for (int x = first; x <= last; ++x) rowSamples[x - first] = glm::vec3(readPixel(*frame.displayColor, x, row));
        return glm::vec3(readPixel(*frame.displayColor, 2, 2));
    };

    Samples original{}, final{}, edges{}, weights{};
    const auto originalFlat = sample(original);
    options.display.antiAliasing = DisplayAntiAliasing::SMAA;
    require(sample(final) == originalFlat, "SMAA changed a flat background");
    options.display.smaaView = SmaaView::Edges;
    require(sample(edges) == glm::vec3(0.f), "SMAA marked a flat background as an edge");
    options.display.smaaView = SmaaView::Weights;
    require(sample(weights) == glm::vec3(0.f), "SMAA weighted a flat background");

    std::array<glm::vec3, 4> peaks{};
    for (int x = first; x <= last; ++x) {
        const auto i = x - first;
        peaks[0] = glm::max(peaks[0], edges[i]);
        peaks[1] = glm::max(peaks[1], weights[i]);
        // 左侧三角形有静态斜边，右侧单独取样细杆。
        const auto section = x < 32 ? 2 : 3;
        peaks[section] = glm::max(peaks[section], glm::abs(final[i] - original[i]));
    }
    require(peaks[0].x > .99f && glm::length(peaks[1]) > .05f, "SMAA diagnostics lost edge or area weights");
    require(peaks[2].r > .01f && peaks[3].r > .01f, "SMAA did not filter both the diagonal and the thin rod");
    std::cout << "SMAA diagonal delta=" << peaks[2].r << ", rod delta=" << peaks[3].r
              << ", peak weight=" << glm::length(peaks[1]) << '\n';
    return peaks;
}

std::unique_ptr<RenderTarget> resolveSsaaReference(RenderContext& context, AssetManager& assets, const Texture2D& supersampled,
    const FrameCallback& beginFrame, const FrameCallback& endFrame) {
    constexpr int factor = 4;
    require(supersampled.width() == extent * factor && supersampled.height() == extent * factor,
        "SSAA fixture did not render a 4x scene");
    const auto quad = createFullscreenQuad(context);
    const ShaderHandle downsample("tests/ssaa-area");
    auto& shaders = assets.getShaderLibrary();
    shaders.registerPass(downsample.name, ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "tests/fixtures/ssaa_area.frag", ""});
    const auto shader = shaders.getPassStrict(downsample, ShaderPassType::Forward);
    RenderTargetDesc desc;
    desc.width = desc.height = extent;
    desc.colors.emplace_back().format = TextureFormat::RGBA32_Float;
    auto target = std::make_unique<RenderTarget>(context, desc);
    require(quad && shader && target->isValid(), "could not initialize SSAA area reference");

    beginFrame();
    require(context.transitionTexture(supersampled, TextureAccess::ShaderSample, {}) &&
        context.beginRendering(target->framebuffer()), "could not render SSAA area reference");
    DepthStencilState depth;
    depth.depthTest = depth.depthWrite = false;
    context.setDepthStencilState(depth);
    GraphicsPipeline pipeline;
    pipeline.shader = shader.get();
    pipeline.rasterizationState.cullMode = CullMode::None;
    context.bindPipeline(pipeline);
    shader->setInt("screenTexture", 0);
    context.bindTexture2D(0, &supersampled);
    context.draw(*quad, 0, 6);
    context.endRendering();
    require(context.checkErrors("SSAA area reference"), "SSAA area resolve reported errors");
    endFrame();
    return target;
}

RenderFrameInput createSpatialAaReferenceScene(AssetManager& assets, float worldUnitsPerPixel) {
    auto input = display_tests::createEdgeScene(assets);
    MeshAsset mesh;
    mesh.name = "Subpixel glyph and pickets";
    mesh.hasNormals = true;
    const auto quad = [&](float left, float bottom, float right, float top) {
        const auto base = static_cast<unsigned>(mesh.vertices.size());
        for (auto p : {glm::vec2(left, bottom), glm::vec2(right, bottom), glm::vec2(right, top), glm::vec2(left, top)}) {
            MeshVertex vertex{};
            vertex.position = glm::vec3((p - float(extent) / 2.f) * worldUnitsPerPixel, 0.f);
            vertex.normal = {0.f, 0.f, 1.f};
            mesh.vertices.push_back(vertex);
            mesh.localBounds.encapsulate(vertex.position);
        }
        mesh.indices.insert(mesh.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    };
    // 字形 F 的竖笔画覆盖参考探针正好半个像素。横笔画从竖笔画右缘开始。
    quad(50.25f, 43.f, 50.75f, 56.f);
    quad(50.75f, 55.f, 56.f, 56.f);
    quad(50.75f, 50.f, 54.f, 51.f);
    for (int i = 0; i < 5; ++i) {
        const float x = 17.2f + 2.4f * i;
        quad(x, 45.f, x + .45f, 57.f);
    }
    auto& detail = input.instances.emplace_back();
    detail.meshResource = mesh_test::upload(assets, "tests:spatial-aa-details", mesh);
    detail.materialAsset = input.instances.front().materialAsset;
    detail.localBounds = mesh.localBounds;
    detail.castShadows = false;
    return input;
}

std::array<float, 9> verifySpatialAaReference(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    const float worldUnitsPerPixel = 3.f * std::tan(glm::radians(camera.verticalFov() * .5f)) / (extent * .5f);
    auto input = createSpatialAaReferenceScene(assets, worldUnitsPerPixel);
    require(input.instances.front().meshResource && input.instances.back().meshResource,
        "could not upload SSAA reference scene");
    RenderFrameOptions options;
    options.clearColor = glm::vec4(.025f, .025f, .025f, 1.f);
    options.display.exposure = 1.f;
    const auto render = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        endFrame();
        require(frame.color, "missing SSAA reference scene HDR");
        return frame;
    };
    constexpr int factor = 4;
    const std::array probes{glm::ivec2(22, 32), glm::ivec2(23, 32), glm::ivec2(46, 32),
        glm::ivec2(47, 32), glm::ivec2(50, 46), glm::ivec2(51, 50)};
    renderer.resize(extent * factor, extent * factor);
    const auto high = render();
    const auto area = resolveSsaaReference(context, assets, *high.color, beginFrame, endFrame);
    const auto hdrAt = [&](glm::ivec2 p) { return readPixel(*area->colorTexture(), p.x, p.y).r; };
    require(std::abs(hdrAt({2, 2}) - .025f) < .0001f, "SSAA weights did not preserve flat HDR energy");
    require(std::abs(hdrAt({50, 46}) - (3.f + .025f) * .5f) < .0005f, "SSAA did not integrate the half-pixel glyph");
    std::array<float, std::tuple_size_v<decltype(probes)>> reference{};
    for (std::size_t i = 0; i < probes.size(); ++i) {
        // 在 HDR 面积平均后再应用固定曝光，对照用于显示的同一映射曲线。
        reference[i] = 1.f - std::exp(-hdrAt(probes[i]));
    }

    renderer.resize(extent, extent);
    options.display.enabled = true;
    constexpr std::array modes{DisplayAntiAliasing::None, DisplayAntiAliasing::FXAA,
        DisplayAntiAliasing::FXAA, DisplayAntiAliasing::SMAA};
    constexpr std::array names{"Off", "FXAA Low", "FXAA High", "SMAA 1x"};
    std::array<float, 9> metrics{};
    metrics.back() = hdrAt({50, 46});
    for (std::size_t m = 0; m < modes.size(); ++m) {
        input.instances.back().worldMatrix[3].x = 0.f;
        options.display.antiAliasing = modes[m];
        options.display.fxaaQuality = m == 1 ? FxaaQuality::Low : FxaaQuality::High;
        const auto display = render().displayColor;
        require(display && display->width() == extent && display->height() == extent, "missing native display comparison");
        float error = 0.f;
        for (std::size_t i = 0; i < probes.size(); ++i) {
            const auto p = probes[i];
            const float difference = readPixel(*display, p.x, p.y).r - reference[i];
            error += difference * difference;
        }
        metrics[2 * m] = std::sqrt(error / float(probes.size()));
        constexpr unsigned count = 8;
        float sum = 0.f, squared = 0.f;
        for (unsigned phase = 0; phase < count; ++phase) {
            input.instances.back().worldMatrix[3].x = .25f * phase * worldUnitsPerPixel;
            const auto moving = render();
            require(moving.displayColor, "missing display during picket motion");
            const float value = readPixel(*moving.displayColor, 20, 48).r;
            sum += value;
            squared += value * value;
        }
        const float mean = sum / count;
        metrics[2 * m + 1] = squared / count - mean * mean;
        require(std::isfinite(metrics[2 * m]) && std::isfinite(metrics[2 * m + 1]), "non-finite AA quality metric");
        std::cout << "SSAA oracle " << names[m] << ": static RMSE=" << metrics[2 * m]
                  << ", moving picket variance=" << metrics[2 * m + 1] << '\n';
    }
    require(metrics[1] > .005f && metrics[0] > .04f, "AA reference fixture did not contain moving and static aliasing");
    return metrics;
}

struct SceneAttachmentSupport {
    bool hdrColor;
    bool depthStencil;
};

SceneAttachmentSupport querySceneAttachmentSupport(const RenderContext& context, std::uint32_t samples) {
    // 单采样 HDR 颜色附件同时用作解析后供采样的目标。
    const auto colorUsage = samples == 1
        ? TextureUsage::ColorAttachment | TextureUsage::Sampled | TextureUsage::ResolveDestination
        : TextureUsage::ColorAttachment | TextureUsage::ResolveSource;
    const auto depthUsage = samples == 1
        ? TextureUsage::DepthStencilAttachment | TextureUsage::Sampled : TextureUsage::DepthStencilAttachment;
    return {context.supportsAttachmentSamples(TextureFormat::RGBA32_Float, colorUsage, samples),
            context.supportsAttachmentSamples(TextureFormat::D24_UNorm_S8_UInt, depthUsage, samples)};
}

struct SampledFramePixels { glm::vec4 foreground, background; };

SampledFramePixels sampleFrameTexture(RenderContext& context, AssetManager& assets, const Texture2D& source, glm::ivec2 foregroundPixel,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    const auto quad = createFullscreenQuad(context);
    ShaderHandle handle(ShaderLibrary::ScreenShaderName());
    handle.defines.push_back("SCREEN_FRAMEBUFFER_SRGB");
    const auto shader = assets.getShaderLibrary().getPassStrict(handle, ShaderPassType::Forward);
    RenderTargetDesc outputDesc;
    outputDesc.width = source.width();
    outputDesc.height = source.height();
    outputDesc.colors.emplace_back().format = TextureFormat::RGBA32_Float;
    RenderTarget output(context, outputDesc);
    require(quad && shader && output.isValid(), "could not create frame texture sampling fixture");

    beginFrame();
    require(context.transitionTexture(source, TextureAccess::ShaderSample, {}) &&
        context.beginRendering(output.framebuffer()), "could not sample frame texture");
    DepthStencilState depth;
    depth.depthTest = depth.depthWrite = false;
    context.setDepthStencilState(depth);
    GraphicsPipeline pipeline;
    pipeline.shader = shader.get();
    pipeline.rasterizationState.cullMode = CullMode::None;
    context.bindPipeline(pipeline);
    shader->setInt("screenTexture", 0);
    context.bindTexture2D(0, &source);
    context.draw(*quad, 0, 6);
    context.endRendering();
    endFrame();
    return {readPixel(*output.colorTexture(), foregroundPixel.x, foregroundPixel.y), readPixel(*output.colorTexture(), 2, 2)};
}

struct SceneDepthSamples { float foreground, background; };

SceneDepthSamples sampleSceneDepth(RenderContext& context, AssetManager& assets, const Texture2D& depth, glm::ivec2 pixel,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    const auto samples = sampleFrameTexture(context, assets, depth, pixel, beginFrame, endFrame, readPixel);
    return {samples.foreground.r, samples.background.r};
}

void verifySceneDepth(const char* backend, RenderContext& context, AssetManager& assets, const RenderedFrame& frame,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    require(frame.sceneDepth && frame.sceneDepth->desc().format == TextureFormat::D24_UNorm_S8_UInt &&
        frame.sceneDepth->desc().samples == 1 && frame.sceneDepth->width() == extent && frame.sceneDepth->height() == extent,
        "scene depth export is missing or has the wrong description");
    // 夹具前景三角形位于世界坐标 z=0 的平面上。
    const auto clip = frame.view.viewProjection() * glm::vec4(0, 0, 0, 1);
    const float expected = .5f * (clip.z / clip.w + 1.f);
    const auto [foreground, background] = sampleSceneDepth(context, assets, *frame.sceneDepth, {14, 24}, beginFrame, endFrame, readPixel);
    std::cout << "Scene depth " << backend << " foreground=" << foreground << " expected=" << expected
              << " background=" << background << '\n';
    require(std::abs(foreground - expected) < .00002f && background == 1.f,
        "sampled scene depth disagrees with projected geometry or background clear");
}

void verifyNormalRoughness(const char* backend, RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    MeshAsset mesh;
    mesh.hasNormals = mesh.hasTexCoords = mesh.hasTangents = true;
    const glm::vec3 normal = glm::vec3(1, 2, -2) / 3.f;
    for (const auto position : {glm::vec3(-.8f, -.8f, 0), glm::vec3(.8f, -.8f, 0), glm::vec3(0, .8f, 0)}) {
        mesh.vertices.push_back({position, normal, {.5f, .5f}, {1, 0, 0}, glm::cross(normal, glm::vec3(1, 0, 0))});
        mesh.localBounds.encapsulate(position);
    }
    mesh.indices = {0, 1, 2};
    auto material = std::make_shared<MaterialAsset>();
    material->material.doubleSided = true;
    material->material.roughness = .8f;
    RenderFrameInput input;
    auto& instance = input.instances.emplace_back();
    instance.meshResource = mesh_test::upload(assets, "tests:normal-roughness", mesh);
    instance.localBounds = mesh.localBounds;
    instance.materialAsset = material;
    instance.supportsNormalMapping = true;
    require(instance.meshResource != nullptr, "normal fixture geometry unavailable");
    Renderer renderer(context, assets);
    Camera camera({0, 0, 3});
    RenderFrameOptions options;
    const auto draw = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        endFrame();
        require(frame.color, "normal export lost HDR");
        return frame;
    };
    require(!draw().sceneNormalRoughness && renderer.getRenderTargetPoolStats().acquireCount == 0, "disabled normals allocated a target");
    options.exportNormalRoughness = true;
    const auto check = [&](glm::vec4 expected) {
        const auto frame = draw();
        require(frame.sceneNormalRoughness && frame.sceneNormalRoughness->desc().format == TextureFormat::RGBA8_UNorm &&
            (frame.sceneVelocity != nullptr) == options.exportSceneVelocity, "surface output selection disagrees with request");
        const auto packed = readPixel(*frame.sceneNormalRoughness, extent / 2, extent / 2);
        std::cout << "Normal roughness " << backend << " packed=(" << packed.r << ',' << packed.g << ',' << packed.b << ',' << packed.a << ")\n";
        require(glm::all(glm::lessThanEqual(glm::abs(packed - expected), glm::vec4(.51f / 255.f))) &&
            readPixel(*frame.sceneNormalRoughness, 2, 2) == glm::vec4(0), "incorrect packed normal, roughness or coverage");
    };
    // (1,2,-2) 折到 (.6,.8)，绕 Z 转 90 度后 (-2,1,-2) 折到 (-.8,.6)。
    check({.8f, .9f, .8f, 1});
    instance.worldMatrix = glm::rotate(glm::mat4(1), glm::radians(90.f), glm::vec3(0, 0, 1));
    check({.1f, .8f, .8f, 1});
    instance.worldMatrix = glm::rotate(glm::mat4(1), glm::radians(180.f), glm::vec3(0, 1, 0));
    check({.8f, .1f, .8f, 1});
    instance.worldMatrix = glm::mat4(1);
    const auto texture = [&](glm::vec4 texel) -> std::shared_ptr<Texture2D> {
        TextureDesc desc;
        desc.width = desc.height = 1;
        desc.format = TextureFormat::RGBA32_Float;
        TextureUpload2D upload{&texel, sizeof(texel)};
        auto result = context.createTexture(desc, &upload);
        require(result != nullptr, "normal fixture texture unavailable");
        return result;
    };
    material->material.setNormalMap(texture({1, .5f, .5f, 1}));
    material->material.setMetallicRoughnessMap(texture({1, .25f, 1, 1}));
    material->material.workflow = MaterialWorkflow::MetallicRoughness;
    options.exportSceneVelocity = true;
    // 切线 X 正交化后正比于 (8,-2,2)，粗糙度用贴图绿通道乘材质系数。
    check({5.f / 6.f, 5.f / 12.f, .2f, 1});
    // UV0 的切线是 +X，UV1=(y,-x) 的切线是 +Y。读回八面体编码验证旋转与镜像手性。
    mesh.hasTexCoords1 = true;
    for (auto& vertex : mesh.vertices) {
        vertex.normal = {0, 0, 1};
        vertex.tangent = {1, 0, 0};
        vertex.bitangent = {0, 1, 0};
        vertex.texCoords = {vertex.position.x, vertex.position.y};
        vertex.texCoords1 = {vertex.position.y, -vertex.position.x};
    }
    instance.meshResource = mesh_test::upload(assets, "tests:normal-uv", mesh);
    check({1, .5f, .2f, 1});
    auto& uv = material->material.normalUV;
    uv.set = 1;
    check({.5f, 1, .2f, 1});
    uv.rotation = glm::radians(90.f);
    check({1, .5f, .2f, 1});
    uv.rotation = 0.f;
    uv.scale.x = -1.f;
    check({.5f, 0, .2f, 1});
    // 镜像 U 只反转切线，副切线仍沿 -X。
    material->material.setNormalMap(texture({.5f, 1, .5f, 1}));
    check({0, .5f, .2f, 1});
    uv.scale.x = 0.f;
    check({.5f, .5f, .2f, 1});
    material->material.alphaMode = MaterialAlphaMode::Mask;
    material->material.opacity = .1f;
    check(glm::vec4(0));
    options.sceneSamples = 4;
    const auto msaa = draw();
    require((msaa.sceneNormalRoughness != nullptr) == (msaa.sceneSamples == 1), "normal output disagrees with actual samples");
}

void verifyDeviceDeformation(const char* backend, RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    RenderFrameOptions options;
    options.exportNormalRoughness = true;
    options.exportSceneDepth = true;
    auto material = std::make_shared<MaterialAsset>();
    material->material.emissiveColor = {.5f, .25f, 0.f};
    const glm::dmat4 identity(1.);
    const auto move = [&identity](double x) { return glm::translate(identity, glm::dvec3(x, 0., 0.)); };
    const auto quarter = glm::rotate(identity, glm::radians(90.), glm::dvec3(0., 0., 1.));
    const auto geometry = [](const std::vector<glm::vec3>& points, glm::vec3 normal, glm::vec3 tangent) {
        auto mesh = std::make_shared<MeshAsset>();
        mesh->hasNormals = mesh->hasTangents = mesh->hasTexCoords = mesh->hasSkin = true;
        for (const auto& point : points) {
            MeshVertex vertex{point, normal, {.5f, .5f}, tangent, glm::cross(normal, tangent)};
            vertex.weights[0] = 255;
            mesh->indices.push_back(static_cast<std::uint32_t>(mesh->vertices.size()));
            mesh->vertices.push_back(vertex);
            mesh->localBounds.encapsulate(point);
        }
        return mesh;
    };
    const auto draw = [&](const char* key, const std::shared_ptr<MeshAsset>& mesh, MeshPose pose,
        const glm::mat4& world, const Camera& camera, glm::vec2 expectedNormal) {
        mesh->resource = mesh_test::upload(assets, key, *mesh);
        require(bool(mesh->resource), "could not upload device deformation fixture");
        RenderFrameInput input;
        DirectionLight light({-.3f, -.4f, -1.f}, {1.f, 1.f, 1.f}, .2f);
        light.shadowSettings.width = light.shadowSettings.height = 128;
        light.shadowSettings.maxDistance = 10.f;
        input.directionalLight = &light;
        auto& instance = input.instances.emplace_back();
        instance.meshResource = mesh->resource;
        instance.materialAsset = material;
        instance.worldMatrix = world;
        instance.localBounds = mesh->localBounds;
        instance.deformation = std::make_shared<const MeshDeformationFrame>(MeshDeformationFrame{mesh, std::move(pose)});
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        endFrame();
        require(frame.color && frame.sceneNormalRoughness && frame.sceneDepth &&
            renderer.getLastRenderGraphStats().failedPassCount == 0, "device deformation lost a surface pass");
        const auto color = readPixel(*frame.color, extent / 2, extent / 2);
        const auto normal = readPixel(*frame.sceneNormalRoughness, extent / 2, extent / 2);
        const auto [depth, clear] = sampleSceneDepth(context, assets, *frame.sceneDepth, {extent / 2, extent / 2},
            beginFrame, endFrame, readPixel);
        std::cout << backend << " " << key << ": color " << color.r << ", packed normal "
                  << normal.r << ',' << normal.g << ", depth " << depth << '\n';
        const auto clip = frame.view.projection * glm::vec4(0.f, 0.f, -3.f, 1.f);
        const auto expectedDepth = .5f * (clip.z / clip.w + 1.f);
        require(color.r > .45f && normal.a == 1.f && std::abs(depth - expectedDepth) < 2e-5f &&
            glm::length(glm::vec2(normal) - expectedNormal) < .006f && clear == 1.f,
            "device deformation geometry, signed normal or depth did not match the known surface");
    };

    const std::vector<glm::vec3> points{{2.f, 0.f, 0.f}, {2.6f, 0.f, 0.f}, {2.f, .6f, 0.f}};
    const glm::vec3 z(0.f, 0.f, 1.f);
    auto shapeMesh = geometry(points, z, {1, 0, 0});
    auto shape = std::make_shared<MeshDeformation>();
    shape->joints = {{0, glm::mat4(move(-1.))}};
    shape->morphTargets.resize(1);
    shape->morphTargets[0].positionDeltas.assign(points.size(), {1.f, 0.f, 0.f});
    shapeMesh->deformation = shape;
    const auto posed = makeMeshPose(*shape, identity, {move(1.) * quarter}, {1.f}).value();
    // 三角形的形变后世界顶点为 (11,2)、(11,2.6)、(10.4,2)。相机中心落在重心。
    draw("tests:gpu-morph-before-skin", shapeMesh, posed, glm::mat4(move(10.)), Camera({10.8f, 2.2f, 3.f}), {.5f, .5f});

    auto nonUnitMesh = geometry(points, z, {1, 0, 0});
    auto nonUnit = std::make_shared<MeshDeformation>();
    nonUnit->joints = shape->joints;
    nonUnitMesh->deformation = nonUnit;
    // 当前网格空间 T5，关节空间 T4 Rz90。世界三角形从 (14,1) 开始，重心 (13.8,1.2)。
    const auto moved = makeMeshPose(*nonUnit, move(5.), {move(4.) * quarter}, {}).value();
    draw("tests:gpu-non-unit-mesh", nonUnitMesh, moved, glm::mat4(move(15.)), Camera({13.8f, 1.2f, 3.f}), {.5f, .5f});

    const glm::vec3 u(0, 0, 1), v(1, -1, 0);
    auto normalMesh = geometry({glm::vec3(0), u, v}, glm::normalize(glm::cross(u, v)), u);
    auto normalDeformation = std::make_shared<MeshDeformation>();
    normalDeformation->joints = {{0, glm::mat4(1.f)}};
    normalMesh->deformation = normalDeformation;
    const auto scaled = makeMeshPose(*normalDeformation, identity, {glm::scale(identity, {3., 1., 2.})}, {}).value();
    const auto expected = glm::normalize(glm::vec3(1, 3, 0));
    Camera normalCamera(glm::vec3(1.f, -1.f / 3.f, 2.f / 3.f) + expected * 3.f);
    normalCamera.setOrientation(180.f, -glm::degrees(std::atan(3.f)));
    // (1,3,0) 的两分量八面体编码为 (0.625,0.875)，符号参与比较。
    draw("tests:gpu-signed-skin-normal", normalMesh, scaled, glm::mat4(1.f), normalCamera, {.625f, .875f});
    // 关节统一缩小 1e-12，实例再放大 1e12。几何和方向应与上面的法线夹具一致。
    auto tinyNormalMesh = geometry({glm::vec3(0), u, v}, glm::normalize(glm::cross(u, v)), u);
    tinyNormalMesh->deformation = normalDeformation;
    const auto tiny = makeMeshPose(*normalDeformation, identity, {glm::scale(identity, {3e-12, 1e-12, 2e-12})}, {}).value();
    draw("tests:gpu-small-skin-normal", tinyNormalMesh, tiny, glm::scale(glm::mat4(1.f), glm::vec3(1e12f)),
        normalCamera, {.625f, .875f});

    std::vector<glm::vec3> splitPoints;
    for (std::size_t i = 0; i < 129; ++i) {
        const float x = i == 128 ? 0.f : 20.f;
        splitPoints.insert(splitPoints.end(), {{x - .5f, -.5f, 0.f}, {x + .5f, -.5f, 0.f}, {x, .5f, 0.f}});
    }
    auto splitMesh = geometry(splitPoints, z, {1, 0, 0});
    auto split = std::make_shared<MeshDeformation>();
    split->joints.resize(129);
    splitMesh->deformation = split;
    MeshPose splitPose;
    splitPose.joints.resize(129, glm::mat4(1.f));
    splitPose.joints.back() = glm::mat4(move(1.));
    for (std::size_t i = 0; i < splitMesh->vertices.size(); ++i)
        splitMesh->vertices[i].joints[0] = static_cast<std::uint16_t>(i / 3);
    // 非零索引起点仍应映射到来源面号。第 128 面在设备批次中改用局部关节索引。
    const auto batches = splitSkinTriangles(*splitMesh, {3, 128 * 3}, 64).value();
    require(batches.size() == 2 && batches[0].sourceFaces.front() == 1 && batches[1].sourceFaces.back() == 128 &&
        batches[1].sourceJoints.back() == 128, "palette partition lost original face or joint identity");
    draw("tests:gpu-split-joints", splitMesh, std::move(splitPose), glm::mat4(1.f), Camera({1.f, 0.f, 3.f}), {.5f, .5f});

    const auto imported = assets.loadModelAsset("tests/fixtures/two_joints_morph.gltf");
    Scene scene("imported deformation");
    require(imported && scene.attachModel(*imported, scene.getInstanceId()), "could not attach imported deformation fixture");
    const auto root = scene.getRootChildren().front()->getId();
    const auto meshIndex = imported->animations.at(0).tracks.at(1).node;
    const auto* attachment = scene.findModelNode(root, meshIndex);
    require(attachment, "could not locate the intended glTF attachment");
    for (auto* node : scene.getMeshNodes())
        if (node != attachment) node->setVisible(false);
    ModelPlaybackState playback;
    playback.sample.first = ModelClipSample{0, 0.};
    playback.looping = false;
    require(scene.setModelPlayback(root, playback), "could not set glTF animation start");
    const Camera importedCamera({7.f + 1.f / 3.f, 1.f / 3.f, -3.f}, {0, 1, 0}, 90.f);
    const auto sample = [&]() {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, importedCamera, options);
        endFrame();
        require(frame.sceneNormalRoughness, "imported glTF lost the surface output");
        return readPixel(*frame.sceneNormalRoughness, extent / 2, extent / 2);
    };
    const auto start = sample();
    require(scene.stepModelPlayback(root, 1.), "could not advance imported glTF to its final key");
    const auto end = sample();
    std::cout << backend << " imported glTF: normal coverage " << start.a << " -> " << end.a
              << ", packed normal " << end.r << ',' << end.g << '\n';
    // 末键的关节位移与 morph 位移各沿 X 增加 1。法线 (0,0.25,-1) 的八面体编码为 (0.9,1)。
    require(start.a == 0.f && end.a == 1.f && glm::length(glm::vec2(end) - glm::vec2(.9f, 1.f)) < .006f,
        "normal scene rendering did not follow the imported joint and morph animation");
    auto overridePose = scene.modelPlayback(root)->state();
    overridePose.morphOverrides[{meshIndex, 0, 0}] = 0.f;
    require(scene.setModelPlayback(root, overridePose) && sample().a == 0.f,
        "device drawing ignored the discrete instance morph override");
    overridePose.morphOverrides.clear();
    require(scene.setModelPlayback(root, overridePose) && sample().a == 1.f,
        "device drawing did not recover the current animated morph");
}

void verifyDeformedVelocity(const char* backend, RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel, const FrameCallback& failNextScene) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    auto mesh = std::make_shared<MeshAsset>();
    mesh->hasSkin = mesh->hasNormals = true;
    mesh->material = std::make_shared<MaterialAsset>();
    mesh->material->material.emissiveColor = {.5f, 0.f, 0.f};
    for (auto position : {glm::vec3(-.9f, -.8f, 0.f), glm::vec3(.9f, -.8f, 0.f), glm::vec3(0.f, .8f, 0.f)}) {
        MeshVertex vertex{position, {0.f, 0.f, 1.f}};
        vertex.weights[0] = 255;
        mesh->vertices.push_back(vertex);
        mesh->localBounds.encapsulate(position);
    }
    mesh->indices = {0, 1, 2};
    auto deformation = std::make_shared<MeshDeformation>();
    deformation->joints = {{2, glm::mat4(1.f)}};
    deformation->morphTargets.resize(1);
    deformation->morphTargets[0].positionDeltas.assign(3, {1.f, 0.f, 0.f});
    mesh->deformation = deformation;
    mesh->resource = mesh_test::upload(assets, "tests:deformed-motion", *mesh);
    auto model = std::make_shared<ModelAsset>();
    model->meshes.push_back(mesh);
    auto root = std::make_shared<ModelNodeAsset>();
    auto attachment = std::make_shared<ModelNodeAsset>();
    auto joint = std::make_shared<ModelNodeAsset>();
    root->index = 0;
    attachment->index = 1;
    joint->index = 2;
    attachment->parentIndex = joint->parentIndex = root->index;
    attachment->meshIndices = {0};
    root->children = {attachment, joint};
    model->root = root;
    model->nodes = {root, attachment, joint};
    ModelAnimationTrack bone;
    bone.node = joint->index;
    bone.components = 3;
    bone.seconds = {0., 2.};
    bone.values = {0, 0, 0, .8f, 0, 0};
    ModelAnimationTrack morph;
    morph.node = attachment->index;
    morph.property = AnimationProperty::MorphWeights;
    morph.components = 1;
    morph.seconds = {0., 2.};
    morph.values = {0, 1};
    model->animations = {{"关节", 2., {bone}}, {"形变", 2., {morph}}};
    Scene scene("deformed motion");
    require(mesh->resource && scene.attachModel(*model, scene.getInstanceId()), "could not instantiate motion fixture");
    const auto id = scene.getRootChildren().at(0)->getId();
    Renderer renderer(context, assets);
    Camera camera({0.f, 0.f, 3.f});
    RenderFrameOptions options;
    options.exportSceneVelocity = true;
    const auto draw = [&]() {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        return frame;
    };
    const float pixelsPerWorld = .5f * extent / (3.f * std::tan(glm::radians(camera.verticalFov() * .5f)));
    const auto check = [&](const char* stage, float worldDelta, bool valid) {
        const auto frame = draw();
        require(frame.color && frame.sceneVelocity && frame.sceneVelocityValidity, "deformed velocity did not export its attachments");
        const auto velocity = glm::vec2(readPixel(*frame.sceneVelocity, extent / 2, extent / 2)) * float(extent);
        const auto validity = readPixel(*frame.sceneVelocityValidity, extent / 2, extent / 2).r;
        std::cout << backend << " deformed velocity " << stage << ": " << velocity.x << ',' << velocity.y
                  << " validity " << validity << '\n';
        require(glm::length(velocity - glm::vec2(worldDelta * pixelsPerWorld, 0.f)) < .006f && validity == float(valid),
            "deformed velocity or validity disagrees with submitted poses");
    };

    ModelPlaybackState playback;
    playback.sample.first = ModelClipSample{0, 0.};
    require(scene.setModelPlayback(id, playback), "could not start bone clip");
    check("initial", 0.f, false);
    const auto view = camera.getView(1.f);
    const glm::vec2 viewport(extent);
    const glm::vec2 center(32.f, 32.f), edge(58.f, 32.f);
    const auto initialSelection = scene.pickViewport(view, center, viewport);
    require(initialSelection && !initialSelection->hasFace && !scene.pickFace(view, center, viewport) &&
        !scene.pickViewport(view, edge, viewport), "a deformed object exposed bind-pose faces or an enlarged old range");
    require(scene.stepModelPlayback(id, .5), "could not progress the bone clip");
    check("joint", .2f, true);
    const auto movedSelection = scene.pickViewport(view, edge, viewport);
    Mesh* pickedMesh = nullptr;
    require(movedSelection && !movedSelection->hasFace && !scene.pickFace(view, edge, viewport) &&
        scene.pickObject(view, edge, viewport, &pickedMesh) == scene.findNode(movedSelection->node) && pickedMesh,
        "object selection did not follow the current deformed bounds");
    check("paused", 0.f, true);
    check("paused again", 0.f, true);

    playback.sample.first = ModelClipSample{1, 0.};
    require(scene.setModelPlayback(id, playback), "could not jump to the morph clip");
    check("clip switch", 0.f, false);
    require(scene.stepModelPlayback(id, .5), "could not progress the morph clip");
    check("morph", .25f, true);
    playback.sample.first->seconds = .625;
    require(scene.setModelPlayback(id, playback), "could not seek within the morph clip");
    check("seek", 0.f, false);

    require(scene.stepModelPlayback(id, .125), "could not move before the failed frame");
    failNextScene();
    require(!draw().color, "the injected scene failure published color");
    require(scene.stepModelPlayback(id, .0625), "could not move after the failed frame");
    check("after failed frame", 0.f, false);
    const Camera replacement = camera;
    beginFrame();
    const auto cut = renderer.renderFrame(scene, replacement, options);
    endFrame();
    require(cut.sceneVelocityValidity && readPixel(*cut.sceneVelocityValidity, extent / 2, extent / 2).r == 0.f,
        "cutting to a new camera retained the deformation history");
    check("original camera", 0.f, false);
    check("original camera stable", 0.f, true);
    options.viewId.slot = 17;
    check("new view slot", 0.f, false);
    check("new view stable", 0.f, true);
    auto removed = scene.detach(scene.findNode(id));
    require(removed && scene.attachModel(*model, scene.getInstanceId()), "could not replace the deformation instance");
    check("new instance", 0.f, false);
}

bool verifyDeformedPickingPrecision(const char* backend, RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    auto mesh = std::make_shared<MeshAsset>();
    mesh->hasSkin = mesh->hasNormals = true;
    mesh->material = std::make_shared<MaterialAsset>();
    mesh->material->material.emissiveColor = {.5f, 0.f, 0.f};
    // 在 1024 处，2⁻¹⁶ 小于单精度间距的半数。先加 morph 时舍入，再以关节平移抵消 1024。
    // 光栅三角形的 X 范围为 [0,1]，双精度延迟舍入会得到 [0.125,1.125]。
    const float adjacent = 1024.f + 0x1p-13f;
    for (const auto position : {glm::vec3(1024.f, -.5f, 0.f), glm::vec3(adjacent, -.5f, 0.f),
        glm::vec3(1024.f, .5f, 0.f)}) {
        MeshVertex vertex{position, {0.f, 0.f, 1.f}};
        vertex.weights[0] = 255;
        mesh->vertices.push_back(vertex);
        mesh->localBounds.encapsulate(position);
    }
    mesh->indices = {0, 1, 2};
    auto deformation = std::make_shared<MeshDeformation>();
    deformation->joints = {{2, glm::mat4(1.f)}};
    deformation->morphTargets.resize(1);
    deformation->morphTargets[0].positionDeltas.assign(3, {0x1p-16f, 0.f, 0.f});
    mesh->deformation = deformation;
    mesh->resource = mesh_test::upload(assets, "tests:deformed-picking-precision", *mesh);

    auto model = std::make_shared<ModelAsset>();
    model->meshes.push_back(mesh);
    auto root = std::make_shared<ModelNodeAsset>();
    auto attachment = std::make_shared<ModelNodeAsset>();
    auto joint = std::make_shared<ModelNodeAsset>();
    root->index = 0;
    attachment->index = 1;
    joint->index = 2;
    attachment->parentIndex = joint->parentIndex = root->index;
    attachment->meshIndices = {0};
    attachment->morphWeightOverrides = std::vector<float>{1.f};
    joint->localTransform[3].x = -1024.f;
    root->children = {attachment, joint};
    model->root = root;
    model->nodes = {root, attachment, joint};
    Scene scene("deformed picking precision");
    require(mesh->resource && scene.attachModel(*model, scene.getInstanceId()), "could not instantiate deformed picking fixture");
    auto* instance = scene.getRootChildren().front().get();
    instance->getTransform().setLocalScale({8192.f, 1.f, 1.f});
    const auto* node = scene.findModelNode(instance->getId(), attachment->index);
    require(node && node->getMeshes().size() == 1, "could not find deformed picking attachment");
    const auto* expectedMesh = node->getMeshes().front().get();
    Renderer renderer(context, assets);
    const Camera camera({0.f, 0.f, 3.f});
    beginFrame();
    const auto frame = renderer.renderFrame(scene, camera, {});
    endFrame();
    require(bool(frame.color), "deformed picking precision test did not render");
    const auto readback = readPixel(*frame.color, 33, 32);
    const glm::vec2 viewport(extent);
    const glm::vec2 covered(33.5f, 31.5f);
    const auto view = camera.getView(1.f);
    const auto hit = scene.pickViewport(view, covered, viewport);
    Mesh* pickedMesh = nullptr;
    const auto* picked = scene.pickObject(view, covered, viewport, &pickedMesh);
    std::cout << backend << " deformed picking at cancellation: red " << readback.r << ", object " << bool(hit) << '\n';
    return std::abs(readback.r - .6f) < .001f && hit && !hit->hasFace && hit->node == node->getId() &&
        hit->slot == expectedMesh->slotId() && picked == node && pickedMesh == expectedMesh &&
        !scene.pickFace(view, covered, viewport) && !scene.pickViewport(view, {27.5f, 31.5f}, viewport);
}

void verifyToonLighting(const char* backend, RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    Scene scene("Toon lighting");
    auto geometry = std::make_shared<MeshAsset>();
    geometry->hasNormals = geometry->hasTexCoords = true;
    geometry->material = std::make_shared<MaterialAsset>();
    const glm::vec3 perpendicular{0.f, 0.f, 1.f};
    const glm::vec3 slanted{std::sqrt(15.f) / 4.f, 0.f, .25f};
    for (const auto [center, normal] : {std::pair{-.5f, perpendicular}, std::pair{.5f, slanted}}) {
        const auto index = static_cast<std::uint32_t>(geometry->vertices.size());
        // 平面的位置和绕序一致，作者法线可独立跨过 Toon 的明暗阈值。
        for (const auto uv : {glm::vec2(0.f, 0.f), glm::vec2(1.f, 0.f), glm::vec2(1.f, 1.f), glm::vec2(0.f, 1.f)}) {
            const glm::vec3 position(center + .7f * (uv.x - .5f), uv.y - .5f, 0.f);
            MeshVertex vertex{position, normal};
            vertex.texCoords = uv;
            geometry->vertices.push_back(vertex);
            geometry->localBounds.encapsulate(position);
        }
        geometry->indices.insert(geometry->indices.end(), {index, index + 1, index + 2, index, index + 2, index + 3});
    }
    geometry->resource = mesh_test::upload(assets, "tests:toon-light", *geometry);
    auto model = std::make_shared<ModelAsset>();
    model->meshes.push_back(geometry);
    model->root = std::make_shared<ModelNodeAsset>();
    model->root->index = 0;
    model->root->meshIndices = {0};
    model->nodes = {model->root};
    require(geometry->resource && scene.attachModel(*model, scene.getInstanceId()), "could not attach Toon planes");
    scene.getRootChildren().front()->getMeshes().front()->receiveShadows = false;
    auto& material = geometry->material->material;
    material.shadingModel = ShadingModel::Toon;
    material.ambientColor = glm::vec3(0.f);
    material.toonOutlineWidth = 0.f;
    material.toonLightColor = glm::vec3(.8f);
    material.toonShadowColor = glm::vec3(.2f);
    material.toonHighlightColor = glm::vec3(0.f);
    material.toonThreshold = .5f;
    material.toonFeather = .05f;
    auto& sun = *scene.addDirectionalLight(-perpendicular, glm::vec3(1.f), 1.f).getLight();
    Renderer renderer(context, assets);
    const Camera camera({0.f, 0.f, 3.f});
    RenderFrameOptions options;
    options.exportNormalRoughness = true;
    options.clearColor = glm::vec4(0.f, 0.f, 0.f, 1.f);
    const auto capture = [&](const char* stage, bool covered = true) {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && frame.sceneNormalRoughness && renderer.getLastRenderGraphStats().failedPassCount == 0,
            "Toon fixture did not render");
        const glm::vec2 value{readPixel(*frame.color, 19, 32).r, readPixel(*frame.color, 45, 32).r};
        const auto surface = readPixel(*frame.sceneNormalRoughness, 19, 32).a;
        require(surface == float(covered), "Toon color and surface pass disagreed on alpha coverage");
        std::cout << backend << " Toon " << stage << ": " << value.x << ',' << value.y << " coverage " << surface << '\n';
        return value;
    };
    const auto equals = [](const glm::vec2& actual, const glm::vec2& expected) {
        return glm::length(actual - expected) < .008f;
    };
    require(equals(capture("forward"), {.8f, .2f}), "Toon bands do not match the first direction");
    sun.direction = -slanted;
    require(equals(capture("rotated"), {.2f, .8f}), "Toon bands did not swap with the light");
    sun.direction = {-std::sqrt(.75f), 0.f, -.5f};
    require(equals(capture("transition"), {.5f, .8f}), "Toon feather did not interpolate at the authored threshold");
    sun.direction = -perpendicular;
    material.toonHighlightColor = glm::vec3(.25f);
    require(equals(capture("highlight"), {1.05f, .2f}), "Toon highlight used the wrong band");
    material.toonHighlightColor = glm::vec3(0.f);
    material.shadingModel = ShadingModel::Lit;
    const auto lit = capture("Lit");
    require(lit.x > lit.y && std::abs(lit.x - .8f) > .1f, "Lit path ignored the material switch");
    material.shadingModel = ShadingModel::Toon;
    require(equals(capture("Toon restored"), {.8f, .2f}), "Lit to Toon switch retained the old shader");

    const auto solidTexture = [&](const std::array<unsigned char, 4>& texel) -> MaterialTexture {
        TextureDesc desc;
        desc.width = desc.height = 1;
        desc.usage = TextureUsage::Sampled;
        const TextureUpload2D data{texel.data(), texel.size()};
        return context.createTexture2D(desc, &data);
    };
    material.toonRamp = solidTexture({102, 102, 102, 255});
    require(material.toonRamp && equals(capture("ramp"), glm::vec2(.44f)), "Toon ramp was not sampled on both surfaces");

    // 线性面罩让左平面的分数随 U 变化，中间像素的中心为 .49，覆盖约 .111 的分数范围。
    // 阶跃 ramp 使用最近过滤且只有一层，验证带边取决于屏幕覆盖而非采样器 mip 设置。
    const auto makeRow = [&](std::uint32_t width, TexelFilter filter, const auto& texels) -> MaterialTexture {
        TextureDesc desc;
        desc.width = width;
        desc.height = 1;
        desc.sampler.minFilter = desc.sampler.magFilter = filter;
        const TextureUpload2D data{texels.data(), texels.size()};
        return context.createTexture2D(desc, &data);
    };
    std::array<unsigned char, 256 * 4> rampRow;
    for (std::size_t texel = 0; texel < 256; ++texel) {
        for (std::size_t channel = 0; channel < 3; ++channel)
            rampRow[texel * 4 + channel] = texel < 128 ? 0 : 255;
        rampRow[texel * 4 + 3] = 255;
    }
    material.toonRamp = makeRow(256, TexelFilter::Nearest, rampRow);
    material.toonFaceMask = makeRow(2, TexelFilter::Linear, std::array<unsigned char, 8>{0, 0, 0, 255, 255, 255, 255, 255});
    require(material.toonRamp && material.toonFaceMask, "could not upload step ramp and linear face mask");
    sun.direction = {-std::sqrt(.75f), 0.f, -.5f};
    const float pixelsPerWorld = .5f * extent / (3.f * std::tan(glm::radians(camera.verticalFov() * .5f)));
    const float transitionU = .5f + ((19.5f - .5f * extent) / pixelsPerWorld + .5f) / .7f;
    material.toonFaceUV.offset.x = .495f - transitionU;
    beginFrame();
    const auto rampFrame = renderer.renderFrame(scene, camera, options);
    endFrame();
    require(bool(rampFrame.color), "step ramp did not render");
    const auto dark = readPixel(*rampFrame.color, 16, 32).r;
    const auto transition = readPixel(*rampFrame.color, 19, 32).r;
    const auto bright = readPixel(*rampFrame.color, 22, 32).r;
    const float scoreWidth = 2.f / (.7f * pixelsPerWorld);
    const float analytical = .2f + .6f * (.5f + (.49f - .5f) / scoreWidth);
    std::cout << backend << " Toon step ramp: " << dark << ',' << transition << ',' << bright
              << " analytical " << analytical << '\n';
    require(std::abs(dark - .2f) < .008f && std::abs(transition - analytical) < .025f &&
        std::abs(bright - .8f) < .008f, "step ramp ignored score coverage");
    material.toonFaceUV = {};
    material.toonRamp.reset();
    material.toonFaceMask = solidTexture({0, 0, 0, 255});
    sun.direction = {-.8f, 0.f, -.6f};
    require(material.toonFaceMask && equals(capture("face mask"), glm::vec2(.2f)), "Toon face mask did not offset the band");
    material.alphaMode = MaterialAlphaMode::Mask;
    material.diffuseMap = solidTexture({255, 255, 255, 0});
    require(material.diffuseMap && equals(capture("alpha mask", false), glm::vec2(0.f)), "Toon ignored the base texture alpha");
    material.diffuseMap.reset();
    material.toonFaceMask.reset();
    material.alphaMode = MaterialAlphaMode::Opaque;
    sun.intensity = 0.f;
    material.toonRimColor = glm::vec3(.18f);
    require(equals(capture("rim"), {0.f, .18f}), "Toon rim did not use the viewing angle");
    material.toonRimColor = glm::vec3(0.f);

    auto& point = *scene.addPointLight({-.5f, 0.f, 2.f}, glm::vec3(1.f), 1.f).getLight();
    point.attenuation = {1.f, 0.f, 0.f};
    point.range = 30.f;
    options.localLighting.mode = LocalLightingMode::Fixed;
    require(equals(capture("point"), {.8f, .2f}), "Toon point light used a different band function");
    point.intensity = 0.f;

    // 左方受光点投到阻挡物的 X 约为 .1。阻挡物在相机射线以外，仅改变不透明阴影。
    sun.intensity = 1.f;
    sun.direction = {-.6f, 0.f, -.8f};
    sun.directionalShadow.maxDistance = 8.f;
    sun.directionalShadow.filter = DirectionalShadowFilter::Hard;
    auto& receiver = *scene.getRootChildren().front()->getMeshes().front();
    receiver.castShadows = false;
    receiver.receiveShadows = true;
    require(scene.attachModel(*model, scene.getInstanceId()), "could not attach Toon shadow caster");
    auto& blocker = *scene.getRootChildren().back();
    blocker.getTransform().setLocalPosition({.35f, 0.f, .8f});
    blocker.getTransform().setLocalScale({.5f, .6f, 1.f});
    auto& caster = *blocker.getMeshes().front();
    require(equals(capture("shadow"), {.2f, .8f}), "Toon did not retain its authored dark color in a shadow");
    require(caster.setMaterialOverride("alphaMode", MaterialAlphaMode::Mask) &&
        caster.setMaterialOverride("opacity", 0.f), "could not mask the Toon shadow caster");
    require(equals(capture("shadow mask"), {.8f, .8f}), "Toon alpha mask cast an opaque shadow");
}

void verifyToonOutline(const char* backend, RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixels& readPixels) {
    AssetManager assets(context, ".");
    auto geometry = std::make_shared<MeshAsset>();
    geometry->hasNormals = geometry->hasTexCoords = true;
    geometry->material = std::make_shared<MaterialAsset>();
    for (const auto uv : {glm::vec2(0.f), glm::vec2(1.f, 0.f), glm::vec2(1.f), glm::vec2(0.f, 1.f)}) {
        const glm::vec3 position(1.1f * (uv.x - .5f), 1.44f * (uv.y - .5f), 0.f);
        MeshVertex vertex{position, {0.f, 0.f, 1.f}};
        vertex.texCoords = uv;
        geometry->vertices.push_back(vertex);
        geometry->localBounds.encapsulate(position);
    }
    geometry->indices = {0, 1, 2, 0, 2, 3};
    geometry->resource = mesh_test::upload(assets, "tests:toon-outline-quad", *geometry);
    auto model = std::make_shared<ModelAsset>();
    model->meshes.push_back(geometry);
    model->root = std::make_shared<ModelNodeAsset>();
    model->root->index = 0;
    model->root->meshIndices = {0};
    model->nodes = {model->root};
    Scene scene("Toon outline");
    require(geometry->resource && scene.attachModel(*model, scene.getInstanceId()), "could not attach outline plane");

    auto& material = geometry->material->material;
    material.shadingModel = ShadingModel::Toon;
    material.ambientColor = glm::vec3(.8f);
    const glm::vec3 ink{.9f, .03f, .85f};
    material.toonOutlineColor = ink;
    TextureDesc desc;
    desc.width = desc.height = 16;
    desc.sampler.minFilter = desc.sampler.magFilter = TexelFilter::Nearest;
    std::array<unsigned char, 16 * 16 * 4> texels;
    texels.fill(255);
    // 在共面纹理上画 H 与 T。没有透明孔洞，笔画都不参与几何描线。
    for (int y = 3; y < 13; ++y) {
        for (int x = 2; x < 14; ++x) {
            const bool letter = x == 2 || x == 6 || (x < 6 && y == 8) || x == 11 || (x > 8 && y == 12);
            if (!letter) continue;
            const auto i = 4 * (y * 16 + x);
            texels[i] = texels[i + 1] = texels[i + 2] = 16;
        }
    }
    const TextureUpload2D upload{texels.data(), texels.size()};
    material.diffuseMap = context.createTexture2D(desc, &upload);
    require(bool(material.diffuseMap), "could not upload Toon text texture");
    Renderer renderer(context, assets);
    RenderFrameOptions options;
    options.clearColor = {.06f, .08f, .11f, 1.f};
    const auto capture = [&](Scene& drawn, const Camera& camera, int size) {
        renderer.resize(size, size);
        beginFrame();
        const auto frame = renderer.renderFrame(drawn, camera, options);
        endFrame();
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == 0, "Toon outline did not render");
        auto pixels = readPixels(*frame.color);
        require(pixels.size() == static_cast<std::size_t>(size * size), "incorrect Toon outline extent");
        return pixels;
    };
    const auto isOutline = [](const glm::vec4& rgb) { return rgb.b - rgb.g > .3f; };
    const auto isBackground = [&](const glm::vec4& rgb) {
        return glm::length(glm::vec3(rgb) - glm::vec3(options.clearColor)) < .008f;
    };
    int edgeAt64 = 0;
    for (const auto [size, cameraDistance] : {std::pair{64, 3.f}, std::pair{128, 5.f}}) {
        const int row = size / 2;
        const Camera camera({0.f, 0.f, cameraDistance});
        material.toonOutlineWidth = 0.f;
        const auto plain = capture(scene, camera, size);
        int lastCovered = row;
        while (lastCovered + 1 < size && !isBackground(plain[row * size + lastCovered + 1])) ++lastCovered;
        require(lastCovered > row + 6 && lastCovered < size - 5, "outline plane edge missed the measured row");
        if (size == 64) edgeAt64 = lastCovered;
        material.toonOutlineWidth = 3.f;
        const auto pixels = capture(scene, camera, size);
        require(lastCovered + 4 < size, "outline fixture ran out of background");
        int exterior = 0;
        for (int x = lastCovered + 1; x < size; ++x)
            exterior += isOutline(pixels[row * size + x]) ? 1 : 0;
        int letters = 0;
        for (int y = row - 5; y <= row + 5; ++y)
            for (int x = row - 5; x <= row + 5; ++x) {
                const auto index = y * size + x;
                letters += plain[index].r < .1f ? 1 : 0;
                require(glm::length(pixels[index] - plain[index]) < .005f, "a letter acquired a geometry outline");
            }
        std::cout << backend << " Toon outline " << size << " px, distance " << cameraDistance
                  << ": " << exterior << " exterior pixels, text " << letters << '\n';
        require(letters > 3 && exterior == 3 && !isOutline(pixels[row * size + lastCovered + 4]),
            "Toon outline did not keep the authored width in display pixels");
    }

    require(scene.attachModel(*model, scene.getInstanceId()), "could not attach the foreground occluder");
    auto& occluder = *scene.getRootChildren().back();
    occluder.getTransform().setLocalPosition({.45f, 0.f, .7f});
    occluder.getTransform().setLocalScale({.45f, .35f, 1.f});
    auto& foreground = *occluder.getMeshes().front();
    require(foreground.setMaterialOverride("shadingModel", ShadingModel::Lit) &&
        foreground.setMaterialOverride("baseColor", glm::vec3(0.f, 1.f, 0.f)) &&
        foreground.setMaterialOverride("map.baseColor", MaterialTexture{}), "could not set opaque foreground");
    const auto overlap = capture(scene, Camera({0.f, 0.f, 3.f}), 64);
    const auto front = overlap[32 * 64 + edgeAt64 + 1];
    const auto beyond = overlap[44 * 64 + edgeAt64 + 1];
    std::cout << backend << " Toon outline occlusion: foreground " << front.g << ", exposed outline " << beyond.b << '\n';
    require(front.g > .7f && !isOutline(front) && isOutline(beyond), "Toon outline bled over opaque foreground");

    // 深度虽只相隔 .002 世界单位，设备深度仍可分辨。膨胀的边缘必须停在前景之外。
    occluder.getTransform().setLocalPosition({.707f, 0.f, .002f});
    occluder.getTransform().setLocalScale({.23f, .35f, 1.f});
    const auto closeOverlap = capture(scene, Camera({0.f, 0.f, 3.f}), 64);
    const auto closeFront = closeOverlap[32 * 64 + edgeAt64 + 2];
    std::cout << backend << " Toon outline close occlusion: foreground " << closeFront.g << '\n';
    require(closeFront.g > .7f && !isOutline(closeFront), "a small depth separation let Toon outline cover the foreground");

    // 相距 30 与 30.001 的前后平面在 D24 中可分辨，屏幕覆盖相同。
    scene.getRootChildren().front()->getTransform().setLocalScale({10.f, 10.f, 1.f});
    occluder.getTransform().setLocalScale({10.f, 10.f, 1.f});
    occluder.getTransform().setLocalPosition({0.f, 0.f, .001f});
    const Camera farCamera({0.f, 0.f, 30.001f});
    material.toonOutlineWidth = 0.f;
    const auto withoutOutline = capture(scene, farCamera, 64);
    material.toonOutlineWidth = 3.f;
    const auto occluded = capture(scene, farCamera, 64);
    const auto difference = [](const auto& first, const auto& second) {
        float largest = 0.f;
        for (std::size_t i = 0; i < first.size(); ++i)
            largest = (std::max)(largest, glm::length(first[i] - second[i]));
        return largest;
    };
    const auto hiddenDifference = difference(withoutOutline, occluded);
    std::cout << backend << " Toon outline fully occluded at D24 separation: difference " << hiddenDifference << '\n';
    require(hiddenDifference < .005f, "a fully hidden Toon mesh supplied foreground outline parameters");
    occluder.getTransform().setLocalPosition({0.f, 0.f, 0.f});
    const auto depthTie = capture(scene, farCamera, 64);
    require(difference(withoutOutline, depthTie) < .005f, "Toon outline did not respect the winning draw at equal depth");

    // 自定义技术按键名先绘制，在同样的设备深度胜出。其前向程序只写颜色和泛光。
    auto& library = assets.getShaderLibrary();
    const ShaderHandle custom("custom/front");
    library.registerPass(custom.name, ShaderPassType::Forward,
        {"resources/shaders/default_lit.vert", "resources/shaders/default_lit.frag", ""});
    require(bool(library.getPassStrict(custom, ShaderPassType::Forward)), "could not compile the custom occluder");
    auto customFront = std::make_shared<MaterialAsset>();
    customFront->shader = custom;
    customFront->material = foreground.resolvedMaterial();
    foreground.publishMaterialBinding(std::move(customFront), {});
    material.toonOutlineWidth = 0.f;
    const auto customPlain = capture(scene, farCamera, 64);
    require(customPlain[32 * 64 + 32].g > .7f && customPlain[32 * 64 + 32].r < .02f,
        "the custom draw did not actually win the equal-depth test");
    material.toonOutlineWidth = 3.f;
    const auto customOccluded = capture(scene, farCamera, 64);
    const float customDifference = difference(customPlain, customOccluded);
    std::cout << backend << " Toon outline fully occluded by custom draw at equal depth: difference "
              << customDifference << '\n';
    require(customDifference < .005f, "a fully hidden Toon mesh outlined the custom foreground");

    // 自定义程序也可能在 Toon 之后写入更近的颜色与深度，此时必须舍弃旧的轮廓参数。
    const ShaderHandle late("zz/custom/front");
    library.registerPass(late.name, ShaderPassType::Forward,
        {"resources/shaders/default_lit.vert", "resources/shaders/default_lit.frag", ""});
    require(bool(library.getPassStrict(late, ShaderPassType::Forward)), "could not compile the late custom occluder");
    foreground.effectiveMaterialAsset()->shader = late;
    occluder.getTransform().setLocalPosition({0.f, 0.f, .08f});
    material.toonOutlineWidth = 0.f;
    const auto latePlain = capture(scene, farCamera, 64);
    require(latePlain[32 * 64 + 32].g > .7f && latePlain[32 * 64 + 32].r < .02f,
        "the later custom draw did not actually write the nearer color");
    material.toonOutlineWidth = 3.f;
    const auto lateOccluded = capture(scene, farCamera, 64);
    const float lateDifference = difference(latePlain, lateOccluded);
    std::cout << backend << " Toon outline fully occluded by a later nearer draw: difference " << lateDifference << '\n';
    require(lateDifference < .005f, "a nearer draw did not suppress obsolete outline parameters");
    occluder.setVisible(false);
    const auto revealed = capture(scene, farCamera, 64);
    require(std::count_if(revealed.begin(), revealed.end(), isOutline) > 30,
        "Toon outline did not recover after moving the fully overlapping foreground away");

    const auto imported = assets.loadModelAsset("tests/fixtures/two_joints_morph.gltf");
    Scene animated("Toon outline animation");
    require(imported && animated.attachModel(*imported, animated.getInstanceId()), "could not attach animated Toon fixture");
    const auto root = animated.getRootChildren().front()->getId();
    const auto sourceNode = imported->animations.at(0).tracks.at(1).node;
    const auto* selected = animated.findModelNode(root, sourceNode);
    require(selected && !selected->getMeshes().empty(), "could not locate the animated outline mesh");
    for (auto* node : animated.getMeshNodes())
        if (node != selected) node->setVisible(false);
    auto& animatedMesh = *selected->getMeshes().front();
    require(animatedMesh.setMaterialOverride("shadingModel", ShadingModel::Toon) &&
        animatedMesh.setMaterialOverride("toon.outlineColor", ink) &&
        animatedMesh.setMaterialOverride("toon.outlineWidth", 3.f), "could not assign animated outline material");
    ModelPlaybackState playback;
    playback.sample.first = ModelClipSample{0, 0.};
    playback.looping = false;
    require(animated.setModelPlayback(root, playback), "could not set first outline pose");
    const Camera animatedCamera({6.f + 1.f / 3.f, 1.f / 3.f, -5.f}, {0, 1, 0}, 90.f);
    const auto measure = [&](const auto& pixels) {
        double sum = 0.;
        int count = 0;
        for (std::size_t i = 0; i < pixels.size(); ++i) {
            if (!isOutline(pixels[i])) continue;
            sum += double(i % 128);
            ++count;
        }
        require(count > 30, "a posed frame lost its outline");
        return sum / count;
    };
    const auto start = measure(capture(animated, animatedCamera, 128));
    require(animated.stepModelPlayback(root, 1.), "could not advance outline pose");
    const auto end = measure(capture(animated, animatedCamera, 128));
    std::cout << backend << " Toon outline deformation: centroid " << start << " -> " << end << '\n';
    require(std::abs(end - start) > 35., "Toon outline remained near the bind pose");
}

struct CharacterTick {
    glm::ivec2 probe{-1};
    glm::vec2 motion{};
    glm::vec3 toon{};
    glm::vec3 lit{};
    float depth = 1.f;
    std::vector<bool> initialShadow;
    std::vector<bool> movingShadow;
};

struct CharacterGround {
    std::vector<bool> visible;
    std::vector<bool> shadow;
};

unsigned changedShadowPixels(const std::vector<bool>& first, const std::vector<bool>& second) {
    require(first.size() == second.size(), "Vampire shadow readbacks had different sizes");
    unsigned changed = 0;
    for (std::size_t i = 0; i < first.size(); ++i)
        changed += first[i] != second[i];
    return changed;
}

void verifyViewerCharacterProject(RenderContext& context, ViewerLegacyScene legacy, const std::filesystem::path& path,
    bool write) {
    AssetManager assets(context, ".");
    ViewerSession session(assets, ViewerSceneKind::Character, legacy, {}, {});
    auto& scene = session.scene();
    auto& document = session.document();
    const auto character = session.initialSelection();
    require(character && scene.modelPlayback(character) && !document.hasUnsavedChanges(),
        "character project did not start with a clean animated preset instance");
    Mesh* characterMesh = nullptr;
    for (auto* node : scene.getMeshNodes()) {
        if (scene.modelPlaybackRootId(node->getId()) != character) continue;
        for (const auto& mesh : node->getMeshes()) {
            if (mesh->source && mesh->source->deformation) characterMesh = mesh.get();
        }
    }
    require(characterMesh, "could not resolve the skinned mesh of the registered character");
    const auto target = MaterialTarget::capture(scene, *characterMesh, MaterialScope::Instance);
    const glm::vec3 editedColor(.85f, .085f, .175f);
    require(target && characterMesh->resolvedMaterial().diffuseColor != editedColor,
        "the saved color must differ from the preset color");
    if (write) {
        require(editMaterial(document.history(), scene, *target, {{"baseColor", editedColor}}) &&
            document.hasUnsavedChanges() && document.save(path) && !document.hasUnsavedChanges(),
            "OpenGL could not save an actual character material edit");
        std::cout << "OpenGL saved the character preset material edit\n";
    } else {
        const bool opened = document.open(path);
        require(opened, "Vulkan could not reopen the character preset from OpenGL");
        require(target->resolve(scene) == characterMesh && scene.modelPlayback(character) &&
            characterMesh->resolvedMaterial().diffuseColor == editedColor &&
            characterMesh->resolvedMaterial().alphaMode == MaterialAlphaMode::Opaque &&
            !document.hasUnsavedChanges(), "saved material overrides missed the original character instance");
        std::cout << "Vulkan reopened the original skinned instance with its color and opacity overrides\n";
    }
}

bool verifyDisplayEffects(RenderContext& context, const char* backend, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel, const std::filesystem::path& output) {
    constexpr char vertex[] = "resources/shaders/fullscreen.vert";
    constexpr char fragment[] = "resources/shaders/viewer_grade.frag";
    const auto folder = output / backend;
    std::filesystem::create_directories(folder);
    AssetManager assets(context, ".");
    auto& shaders = assets.getShaderLibrary();
    shaders.registerPass("viewer/screen-grade", ShaderPassType::Forward, {vertex, fragment, {}});
    Renderer renderer(context, assets);
    renderer.resize(64, 48);
    Scene scene("Registered display effects");
    Camera camera({0, 0, 3});
    RenderFrameOptions options;
    options.clearColor = {.25f, .25f, .25f, 1.f};
    options.display.enabled = true;
    options.display.exposure = 1.f;
    options.bloom.enabled = false;
    options.exportSceneDepth = true;

    struct Measurements {
        float hdr, display;
        std::size_t passes, resources;
    };
    const auto draw = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        const auto& stats = renderer.getLastRenderGraphStats();
        require(frame.color && frame.displayColor && frame.sceneDepth && !stats.failedPassCount,
            "registered display effect comparison could not read the source attachments");
        return Measurements{readPixel(*frame.color, 32, 24).r, readPixel(*frame.displayColor, 32, 24).r,
            stats.passCount, stats.resourceCount};
    };
    const auto tone = [](float hdr) { return 1.f - std::exp(-hdr); };
    const auto checkColor = [&](const Measurements& value, float hdr, float display, const char* label) {
        std::cout << backend << " " << label << " HDR=" << value.hdr << ", display=" << value.display
            << ", graph passes=" << value.passes << ", resources=" << value.resources << '\n';
        require(std::abs(value.hdr - hdr) < .002f && std::abs(value.display - display) < .002f, label);
    };
    const auto makeEffect = [](const char* id, DisplayEffectStage stage, int priority, float gain, float bias) {
        DisplayEffect effect;
        effect.id = id;
        effect.stage = stage;
        effect.priority = priority;
        effect.technique = ShaderHandle("viewer/screen-grade");
        effect.parameters = {{"gradeGain", gain}, {"gradeBias", glm::vec3(bias)}};
        return effect;
    };
    const auto hdr = DisplayEffectStage::HdrLens;
    const auto linear = DisplayEffectStage::LinearDisplay;
    const auto baseline = draw();
    checkColor(baseline, .25f, tone(.25f), "unregistered baseline");
    const auto requireBaseGraph = [&](const Measurements& measured) {
        require(measured.passes == baseline.passes && measured.resources == baseline.resources,
            "absent, disabled or unloaded effects added graph work");
    };
    auto reserved = makeEffect("reserved", hdr, 0, 1.f, 0.f);
    reserved.parameters.push_back({"effectSourceExtent", 1.f});
    require(!renderer.registerDisplayEffect(reserved), "effect declaration overwrote a renderer-managed parameter");

    // 先登记线性显示与较晚的 HDR 偏移，避免登记顺序恰好等于阶段和优先级顺序。
    auto gain = makeEffect("gain", hdr, 10, 2.f, 0.f);
    auto bias = makeEffect("bias", hdr, 20, 1.f, .125f);
    require(renderer.registerDisplayEffect(makeEffect("display-bias", linear, -100, 1.f, .125f)) &&
        renderer.registerDisplayEffect(bias) && renderer.registerDisplayEffect(gain) &&
        !renderer.registerDisplayEffect(makeEffect("gain", linear, -1, 4.f, 0.f)), "effect registration or duplicate rejection failed");
    const auto ordered = draw();
    checkColor(ordered, .625f, tone(.625f) + .125f, "stage and priority");
    require(ordered.passes == baseline.passes + 3, "registered effects did not add exactly one pass each");
    require(renderer.enableDisplayEffect("bias", false), "could not disable a registered effect");
    checkColor(draw(), .5f, tone(.5f) + .125f, "disabled bias");
    require(renderer.enableDisplayEffect("bias", true), "could not reenable a registered effect");
    checkColor(draw(), .625f, tone(.625f) + .125f, "reenabled bias");
    require(renderer.unregisterDisplayEffect("display-bias") && renderer.unregisterDisplayEffect("gain") &&
        renderer.unregisterDisplayEffect("bias"), "effect unload failed");
    requireBaseGraph(draw());

    bias.priority = gain.priority;
    require(renderer.registerDisplayEffect(bias) && renderer.registerDisplayEffect(gain), "equal-priority registration failed");
    checkColor(draw(), .75f, tone(.75f), "equal priority bias then gain");
    require(renderer.unregisterDisplayEffect("gain") && renderer.unregisterDisplayEffect("bias") &&
        renderer.registerDisplayEffect(gain) && renderer.registerDisplayEffect(bias), "effect registration reversal failed");
    checkColor(draw(), .625f, tone(.625f), "equal priority gain then bias");
    require(renderer.unregisterDisplayEffect("gain") && renderer.unregisterDisplayEffect("bias"), "ordered effect unload failed");

    auto missing = makeEffect("missing", hdr, 0, 3.f, 0.f);
    missing.requiredResources = {DisplayEffectResource::ExposureState};
    require(renderer.registerDisplayEffect(missing), "could not register an effect awaiting exposure input");
    const auto withoutInput = draw();
    checkColor(withoutInput, .25f, tone(.25f), "missing exposure input");
    requireBaseGraph(withoutInput);
    require(renderer.unregisterDisplayEffect("missing"), "could not unload missing-input effect");

    auto withDepth = makeEffect("sample-depth", hdr, 0, 1.5f, 0.f);
    withDepth.technique.defines = {"VIEWER_GRADE_DEPTH"};
    withDepth.requiredResources = {DisplayEffectResource::SceneDepth};
    require(renderer.registerDisplayEffect(withDepth), "could not register a depth-sampling effect");
    checkColor(draw(), .375f, tone(.375f), "declared depth sampled");
    require(renderer.unregisterDisplayEffect("sample-depth"), "could not unload the depth-sampling effect");

    auto extents = makeEffect("scaled", hdr, 0, 1.f, 0.f);
    extents.technique.defines = {"VIEWER_GRADE_EXTENTS"};
    options.renderScale = .5f;
    require(renderer.registerDisplayEffect(extents), "could not register the extent comparison effect");
    checkColor(draw(), .125f, tone(.125f), "different source and destination extents");
    require(renderer.unregisterDisplayEffect("scaled"), "could not unload the extent comparison effect");
    options.renderScale = 1.f;

    const auto fragmentCopy = folder / "grade.frag";
    std::ifstream original(fragment, std::ios::binary);
    const std::string source((std::istreambuf_iterator<char>(original)), std::istreambuf_iterator<char>());
    const auto writeSource = [&](const std::string& text) {
        std::ofstream file(fragmentCopy, std::ios::binary);
        file << text;
        file.close();
        require(bool(file), "could not write the grade shader for reload comparison");
        shaders.requestReload();
    };
    const std::string gainExpression = "sampled.rgb * gradeGain";
    const auto found = source.find(gainExpression);
    require(found != std::string::npos, "could not find the grade equation in the reload fixture");
    writeSource(source);
    shaders.registerPass("viewer/reload-grade", ShaderPassType::Forward, {vertex, fragmentCopy.u8string(), {}});
    auto reload = makeEffect("reload", hdr, 0, 1.5f, 0.f);
    reload.technique = ShaderHandle("viewer/reload-grade");
    require(renderer.registerDisplayEffect(reload), "could not register the reloaded grade");
    checkColor(draw(), .375f, tone(.375f), "reload baseline");
    const auto program = shaders.getPassStrict(reload.technique, ShaderPassType::Forward);
    require(bool(program), "the registered grade program was not published");
    const auto revision = program->programRevision();
    auto modified = source;
    modified.replace(found, gainExpression.size(), "sampled.rgb * gradeGain * .5");
    writeSource(modified);
    checkColor(draw(), .1875f, tone(.1875f), "valid hot reload");
    const auto updated = program->programRevision();
    require(updated > revision, "valid hot reload did not publish a new grade program");
    writeSource(modified + "\nvoid invalid_grade() { invalid grade syntax }\n");
    checkColor(draw(), .1875f, tone(.1875f), "failed reload retains previous output");
    require(program->programRevision() == updated, "failed reload changed the published program");
    const auto mainFunction = modified.find("void main()");
    require(mainFunction != std::string::npos, "could not locate the grade entry point");
    auto expanded = modified;
    expanded.insert(mainFunction, "uniform float gradeOffset;\n");
    const auto outputWrite = expanded.find("vec4(graded, sampled.a)");
    require(outputWrite != std::string::npos, "could not locate the grade output");
    expanded.replace(outputWrite, std::string("vec4(graded, sampled.a)").size(), "vec4(graded + vec3(gradeOffset), sampled.a)");
    writeSource(expanded);
    const auto incompatible = draw();
    checkColor(incompatible, .25f, tone(.25f), "reload with a new undeclared parameter");
    require(program->programRevision() > updated, "the shader with a new parameter did not publish");
    requireBaseGraph(incompatible);
    writeSource(modified);
    checkColor(draw(), .1875f, tone(.1875f), "reload with the declared parameters");
    require(renderer.unregisterDisplayEffect("reload"), "could not unload the reloaded effect");
    const auto unloaded = draw();
    checkColor(unloaded, .25f, tone(.25f), "unloaded effects");
    requireBaseGraph(unloaded);

    // 共享一份新编译的技术。后置效果缺偏移量，不能借用已登记效果的偏移来绘制。
    shaders.registerPass("viewer/isolated-grade", ShaderPassType::Forward, {vertex, fragment, {}});
    auto incomplete = makeEffect("incomplete", hdr, 20, 1.f, 0.f);
    incomplete.technique = ShaderHandle("viewer/isolated-grade");
    incomplete.parameters.pop_back();
    const bool incompleteAccepted = renderer.registerDisplayEffect(incomplete);
    const auto before = draw();
    auto complete = makeEffect("complete", hdr, 10, 1.f, .125f);
    complete.technique = incomplete.technique;
    require(renderer.registerDisplayEffect(complete), "could not register the complete shared-program effect");
    const auto overlap = draw();
    require(renderer.enableDisplayEffect("complete", false), "could not disable the complete shared-program effect");
    const auto after = draw();
    std::cout << backend << " shared-program incomplete registration=" << incompleteAccepted
        << ", HDR before/during/after=" << before.hdr << '/' << overlap.hdr << '/' << after.hdr << '\n';
    return !incompleteAccepted && before.hdr == .25f && overlap.hdr == .375f && after.hdr == .25f &&
        before.passes == baseline.passes && overlap.passes == baseline.passes + 1 && after.passes == baseline.passes;
}

void verifyViewerLegacyProjects(RenderContext& gl, RenderContext& vulkan, const std::filesystem::path& folder) {
    const auto cross = [&](RenderContext& from, RenderContext& to, ViewerLegacyScene sourceKind,
                           ViewerLegacyScene targetKind, const char* file) {
        const auto path = folder / file;
        ViewerProject source(from, ".", ViewerSceneKind::Default, sourceKind, {}, {}, false);
        auto& session = source.session;
        require(session.floorTarget().has_value(), "legacy source viewer did not have a floor material");
        const glm::vec3 color(.75f, .09f, .15f);
        require(editMaterial(session.document().history(), session.scene(), *session.floorTarget(), {{"baseColor", color}}) &&
            session.document().save(path), "could not save the edited legacy project");
        ViewerProjects reopened(to, ".", targetKind, {}, ViewerSceneKind::Default, {}, path);
        auto& next = reopened.current().session;
        const auto* mesh = next.floorTarget() ? next.floorTarget()->resolve(next.scene()) : nullptr;
        require(mesh && mesh->resolvedMaterial().diffuseColor == color && !next.document().hasUnsavedChanges() &&
            next.scene().getMeshNodes().size() == session.scene().getMeshNodes().size(),
            "legacy project opened against the wrong viewer preset");
    };
    cross(gl, vulkan, ViewerLegacyScene::OpenGL, ViewerLegacyScene::Vulkan, "legacy from OpenGL.renderproj");
    cross(vulkan, gl, ViewerLegacyScene::Vulkan, ViewerLegacyScene::OpenGL, "legacy from Vulkan.renderproj");
    std::cout << "Both legacy preset layouts reopened across rendering backends\n";
}

struct ViewerGalleryFrame {
    std::vector<std::uint8_t> rgb;
    SceneFogStatus fog;
};

ViewerGalleryFrame captureViewerGalleryScene(const char* backend, const ViewerSceneEntry& entry, unsigned tick,
    RenderContext& context, ViewerLegacyScene legacy, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixels& readPixels, const std::filesystem::path& output) {
    constexpr int width = 800, height = 600;
    AssetManager assets(context, ".");
    ViewerSession session(assets, entry.kind, legacy, {}, {});
    RenderFrameOptions options;
    options.display.enabled = true;
    options.bloom.enabled = false;
    applyViewerSceneOptions(entry.kind, options);
    prepareViewerProjectFrame(session, entry.kind, options, tick);
    Renderer renderer(context, assets);
    renderer.resize(width, height);
    beginFrame();
    const auto frame = renderer.renderFrame(session.scene(), session.camera(), options);
    endFrame();
    require(frame.displayColor && frame.displayExtent == glm::ivec2(width, height) &&
        renderer.getLastRenderGraphStats().failedPassCount == 0, "viewer gallery offscreen render failed");
    require(entry.kind != ViewerSceneKind::LocalFog || frame.sceneFog == SceneFogStatus::Froxel ||
        frame.froxelFog.fallback != FroxelFogFallback::None, "viewer gallery did not render or report the local fog stage");
    const auto pixels = readPixels(*frame.displayColor);
    require(pixels.size() == std::size_t(width) * height, "viewer gallery offscreen readback had the wrong extent");
    const auto encode = [](float linear) {
        if (!std::isfinite(linear)) throw std::runtime_error("viewer gallery display color was not finite");
        const float color = std::clamp(linear, 0.f, 1.f);
        const float srgb = color <= .0031308f ? 12.92f * color : 1.055f * std::pow(color, 1.f / 2.4f) - .055f;
        return static_cast<std::uint8_t>(std::lround(255.f * srgb));
    };
    std::vector<std::uint8_t> rgb;
    rgb.reserve(std::size_t(width) * height * 3);
    // Engine 的显示纹理从下到上读回。验收文件与窗口 PPM 统一从左上角开始。
    for (int y = height - 1; y >= 0; --y) {
        for (int x = 0; x < width; ++x) {
            const auto& pixel = pixels[std::size_t(y) * width + x];
            for (int channel = 0; channel < 3; ++channel) rgb.push_back(encode(pixel[channel]));
        }
    }
    std::ofstream file(output / (std::string(backend) + '-' + entry.id + ".ppm"), std::ios::binary);
    file << "P6\n" << width << ' ' << height << "\n255\n";
    file.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    file.close();
    require(bool(file), "viewer gallery could not write the offscreen frame");
    const auto camera = frame.view.position;
    std::cout << backend << " offscreen gallery " << entry.id << ", tick " << tick << ", seconds " << options.time
        << ", camera (" << camera.x << ',' << camera.y << ',' << camera.z << "), FOV " << session.camera().verticalFov()
        << ", exposure " << options.display.effectiveExposure() << ", jitter (" << frame.jitterPixels.x << ','
        << frame.jitterPixels.y << "), environment " << session.scene().getEnvironmentHdrPath()
        << ", fog " << sceneFogStatusText(frame.sceneFog) << '\n';
    return {std::move(rgb), frame.sceneFog};
}

void verifyViewerProjectSwitch(RenderContext& context, RenderContext& vulkan, const std::filesystem::path& output) {
    const auto folder = output / newPersistentId();
    std::filesystem::create_directories(folder);
    const auto saved = folder / "saved material.renderproj";
    const auto malformed = folder / "broken.renderproj";
    const auto missingModel = folder / "missing-source.renderproj";
    const auto invalid = folder / "missing-folder" / "failure.renderproj";
    const auto staleSave = folder / "stale.renderproj";
    {
        std::ofstream file(malformed, std::ios::binary);
        file << "render-project-v4 \"viewer-5\" 0\n";
    }
    {
        const auto source = folder / "transient.gltf";
        std::filesystem::copy_file("tests/fixtures/green.gltf", source);
        ViewerProject fixture(context, ".", ViewerSceneKind::PbrGrid, ViewerLegacyScene::OpenGL, {}, {}, false);
        const auto model = fixture.assets.loadModelAsset(source.u8string());
        require(model && fixture.session.document().attachModel(*model) && fixture.session.document().save(missingModel),
            "could not save the missing model fixture");
        require(std::filesystem::remove(source), "could not make the source fixture unavailable");
    }
    ViewerProjects projects(context, ".", ViewerLegacyScene::OpenGL, {}, ViewerSceneKind::PbrGrid, {}, {});
    const auto generation = [&] { return projects.current().session.scene().getInstanceId(); };
    const auto sceneKind = [&] { return projects.current().session.sceneEntry().kind; };
    const auto apply = [&](ProjectActionKind kind, const std::string& value = {}) {
        return projects.apply({kind, generation(), value});
    };
    const auto retire = [](ViewerProjectUpdate update) {
        require(bool(update.previous) && !update.closeWindow, "expected a published replacement project");
        update.previous->session.close();
    };
    const auto selectedMesh = [&]() -> Mesh& {
        auto& session = projects.current().session;
        auto* selected = session.scene().findNode(session.initialSelection());
        require(selected && selected->getMeshes().size() == 1, "material preset lost its initial mesh slot");
        return *selected->getMeshes().front();
    };
    const auto edit = [&](glm::vec3 value) {
        auto& session = projects.current().session;
        auto target = MaterialTarget::capture(session.scene(), selectedMesh(), MaterialScope::Instance);
        require(target && editMaterial(session.document().history(), session.scene(), *target, {{"baseColor", value}}),
            "could not edit the selected project material");
    };

    const auto original = generation();
    const glm::vec3 color(.66f, .14f, .07f);
    edit(color);
    apply(ProjectActionKind::SelectScene, "local-fog");
    require(projects.interaction().confirmLeave && generation() == original, "dirty scene switched without confirmation");
    apply(ProjectActionKind::Cancel);
    require(!projects.interaction().confirmLeave && generation() == original && selectedMesh().resolvedMaterial().diffuseColor == color,
        "cancel changed the dirty project");

    apply(ProjectActionKind::Open, malformed.u8string());
    apply(ProjectActionKind::Discard);
    require(generation() == original && projects.current().session.document().hasUnsavedChanges() &&
        selectedMesh().resolvedMaterial().diffuseColor == color && projects.interaction().status.find("Open failed.") == 0,
        "invalid project replaced the original or lost its edit");
    apply(ProjectActionKind::Open, missingModel.u8string());
    apply(ProjectActionKind::Discard);
    require(generation() == original && projects.current().session.document().history().canUndo() &&
        projects.interaction().status.find("Cannot load model source") != std::string_view::npos,
        "missing source replaced the dirty project or lost its undo record");

    apply(ProjectActionKind::SelectScene, "local-fog");
    apply(ProjectActionKind::SaveBeforeLeaving);
    require(projects.interaction().chooseSavePath, "an unnamed document did not ask for a save location");
    apply(ProjectActionKind::Save, invalid.u8string());
    require(generation() == original && projects.interaction().confirmLeave && projects.current().session.document().hasUnsavedChanges(),
        "failed save advanced the pending scene switch");
    apply(ProjectActionKind::SaveBeforeLeaving);
    retire(apply(ProjectActionKind::Save, saved.u8string()));
    require(generation() != original && sceneKind() == ViewerSceneKind::LocalFog, "save and leave did not activate local fog");
    projects.apply({ProjectActionKind::Save, original, staleSave.u8string()});
    require(!std::filesystem::exists(staleSave) && sceneKind() == ViewerSceneKind::LocalFog, "old-generation action wrote into the new session");

    auto& old = projects.current().session;
    old.modelImport().start(old.scene(), "tests/fixtures/packed.gltf");
    require(old.modelImport().busy(), "could not queue the old generation's model request");
    retire(apply(ProjectActionKind::SelectScene, "motion"));
    auto& motion = projects.current().session;
    RenderFrameOptions motionOptions;
    motion.pollImports(motionOptions);
    require(sceneKind() == ViewerSceneKind::Temporal && !motion.modelImport().busy() && !motion.document().hasUnsavedChanges(),
        "the retired project's model request leaked into the new scene");
    retire(apply(ProjectActionKind::SelectScene, "character"));
    require(sceneKind() == ViewerSceneKind::Character, "character scene did not activate");
    retire(apply(ProjectActionKind::SelectScene, "pbr"));
    auto& session = projects.current().session;
    auto& document = session.document();
    require(sceneKind() == ViewerSceneKind::PbrGrid && !document.hasUnsavedChanges() &&
        selectedMesh().resolvedMaterial().diffuseColor == color && !document.history().canUndo(),
        "returning to the saved scene lost its material or inherited the old edit history");

    auto* object = session.scene().findNode(session.initialSelection());
    require(document.transforms().setVisible(*object, false), "visibility command rejected");
    apply(ProjectActionKind::Close);
    require(projects.interaction().confirmLeave && projects.interaction().canSave && document.hasUnsavedChanges(),
        "node visibility edit did not allow saving before close");
    require(!apply(ProjectActionKind::Cancel).closeWindow && !object->isVisibleSelf(), "cancel closed or altered the project");
    apply(ProjectActionKind::Close);
    require(apply(ProjectActionKind::Discard).closeWindow, "explicitly discarding did not allow close");
    verifyViewerLegacyProjects(context, vulkan, folder);
    std::cout << "Project cancel, failed load, failed save, stale action, four scene presets and close verified; "
              << "saved file " << saved.u8string() << '\n';
}

CharacterTick verifyVampireTick(const char* backend, RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel, const ReadPixels& readPixels,
    std::optional<glm::ivec2> reference = {}) {
    constexpr int size = 128;
    constexpr double initialTick = .5;
    constexpr double elapsed = .125;
    constexpr auto source = "resources/objects/vampire/dancing_vampire.dae";
    AssetManager assets(context, ".");
    const auto asset = assets.loadModelAsset(source);
    require(asset && !asset->animations.empty(), "Vampire failed to import through AssetManager");
    Scene scene("Vampire same tick");
    require(createViewerFloor(scene, assets), "could not prepare the Vampire floor");
    ProjectDocument document(scene, assets, "character-parity");
    require(document.attachModel(*asset), "could not instantiate the imported Vampire");
    auto* root = scene.getRootChildren().back().get();
    const auto handle = root->getId();
    std::vector<Mesh*> shape;
    for (auto* node : scene.getMeshNodes()) {
        if (scene.modelPlayback(node->getId()) != scene.modelPlayback(handle)) continue;
        for (const auto& mesh : node->getMeshes()) {
            if (mesh->source && mesh->source->deformation) shape.push_back(mesh.get());
        }
    }
    require(!shape.empty(), "Vampire did not retain any skinned drawables");
    const auto stateAt = [](double seconds) {
        ModelPlaybackState state;
        state.sample.first = ModelClipSample{0, seconds};
        state.looping = false;
        return state;
    };
    require(scene.setModelPlayback(handle, stateAt(initialTick)), "could not seek the Vampire to the initial tick");

    Bounds framing;
    const auto addBounds = [&] {
        const auto frame = extractRenderFrameInput(scene);
        for (const auto& item : frame.instances) {
            if (!item.deformation || !item.deformation->pose) continue;
            const auto& geometry = *item.deformation->geometry;
            const auto range = item.range.value_or(MeshRange{0, static_cast<std::uint32_t>(geometry.indices.size())});
            const auto bounds = posedMeshBounds(geometry, *item.deformation->pose, range, item.worldMatrix);
            require(bounds.isValid(), "Vampire pose had no finite bounds");
            framing.encapsulate(bounds.min);
            framing.encapsulate(bounds.max);
        }
    };
    addBounds();
    require(scene.stepModelPlayback(handle, elapsed), "could not advance the Vampire before fitting");
    addBounds();
    require(framing.isValid() && scene.setModelPlayback(handle, stateAt(initialTick)), "could not restore the first Vampire tick");
    const auto center = framing.center();
    const auto halfSize = framing.extents();
    const float radius = (std::max)({halfSize.x, halfSize.y, halfSize.z});
    require(radius > .01f && radius < 100.f, "Vampire bounds did not match authored units");
    const Camera camera(center + glm::vec3(0.f, .55f * radius, 3.8f * radius), {0, 1, 0}, -90.f,
        -glm::degrees(std::atan(.55f / 3.8f)));
    const auto setPreset = [&](Scene& target) {
        auto& floor = *target.getRootChildren().front();
        floor.getTransform().setLocalPosition({center.x, framing.min.y - .08f * radius, center.z});
        floor.getTransform().setLocalScale(glm::vec3(.16f * radius));
        auto& light = *target.addDirectionalLight({-.55f, -1.f, -.6f}, {1.f, 1.f, 1.f}, 2.f).getLight();
        // 固定光投影，避免投影体包围盒变化也改变阴影的比较基准。
        light.directionalShadow.fitCamera = false;
        light.directionalShadow.extent = 3.8f * radius;
        light.directionalShadow.filter = DirectionalShadowFilter::Hard;
    };
    setPreset(scene);
    for (auto* mesh : shape) {
        // Collada 原材质被归入透明队列。此用例显式编辑为不透明 Toon，让角色参与场景深度、速度和轮廓。
        require(mesh->setMaterialOverride("alphaMode", MaterialAlphaMode::Opaque) &&
            mesh->setMaterialOverride("opacity", 1.f) &&
            mesh->setMaterialOverride("shadingModel", ShadingModel::Toon) &&
            mesh->setMaterialOverride("toon.outlineWidth", 2.f), "could not author the Vampire Toon material");
    }

    RenderFrameOptions options;
    options.exportSceneDepth = options.exportSceneVelocity = options.exportNormalRoughness = true;
    // 直接读线性 HDR。沿用默认关闭的显示转换、自动曝光及后处理。
    options.clearColor = {.065f, .08f, .11f, 1.f};
    Renderer renderer(context, assets);
    renderer.resize(size, size);
    const auto draw = [&](Renderer& activeRenderer, Scene& activeScene) {
        beginFrame();
        auto frame = activeRenderer.renderFrame(activeScene, camera, options);
        endFrame();
        require(frame.color && frame.sceneDepth && frame.sceneVelocity && frame.sceneVelocityValidity &&
            frame.sceneNormalRoughness && activeRenderer.getLastRenderGraphStats().failedPassCount == 0,
            "Vampire did not produce all requested frame attachments");
        require(frame.sceneDepth->desc().format == TextureFormat::D24_UNorm_S8_UInt &&
            frame.sceneDepth->desc().samples == 1, "Vampire did not render into single-sample D24 depth");
        return frame;
    };
    const auto captureGround = [&](const std::vector<glm::vec4>& colors, const std::vector<glm::vec4>& normals) {
        for (auto* mesh : shape) mesh->castShadows = false;
        const auto litFloor = readPixels(*draw(renderer, scene).color);
        for (auto* mesh : shape) mesh->castShadows = true;
        require(litFloor.size() == size * size && normals.size() == size * size && colors.size() == size * size,
            "Vampire color or normal readback did not match the fixed viewport size");
        CharacterGround ground;
        ground.visible.resize(litFloor.size());
        ground.shadow.resize(litFloor.size());
        for (std::size_t i = 0; i < litFloor.size(); ++i) {
            // 地板的世界 +Y 法线编码为 (.5, 1)，材质粗糙度为 .75。
            ground.visible[i] = normals[i].a == 1.f && std::abs(normals[i].r - .5f) < .008f &&
                normals[i].g == 1.f && std::abs(normals[i].b - .75f) < .008f;
            ground.shadow[i] = ground.visible[i] && litFloor[i].r > colors[i].r + .03f;
        }
        return ground;
    };

    const auto initialInstances = extractRenderFrameInput(scene).instances;
    const auto initial = draw(renderer, scene);
    const auto initialColors = readPixels(*initial.color);
    auto initialGround = captureGround(initialColors, readPixels(*initial.sceneNormalRoughness));
    require(scene.stepModelPlayback(handle, elapsed) && scene.modelPlayback(handle)->state().sample.first->seconds == .625,
        "Vampire evaluation did not reach the shared tick");
    const auto movingInstances = extractRenderFrameInput(scene).instances;
    require(initialInstances.size() == movingInstances.size(), "Vampire drawables changed during playback");
    for (std::size_t i = 0; i < initialInstances.size(); ++i)
        require(initialInstances[i].key == movingInstances[i].key &&
            initialInstances[i].worldMatrix == movingInstances[i].worldMatrix,
            "Vampire shadow comparison moved an instance transform");
    const auto moving = draw(renderer, scene);
    const auto directions = readPixels(*moving.sceneVelocity);
    const auto validity = readPixels(*moving.sceneVelocityValidity);
    require(directions.size() == size * size && validity.size() == size * size,
        "Vampire motion targets did not match the fixed viewport size");
    CharacterTick result;
    if (reference) {
        result.probe = *reference;
    } else {
        float high = 0.f;
        for (int y = 2; y < size - 2; ++y) {
            for (int x = 2; x < size - 2; ++x) {
                const int i = y * size + x;
                const auto velocity = glm::vec2(directions[i]) * float(size);
                const auto magnitude = glm::length(velocity);
                if (magnitude <= high || validity[i].r != 1.f) continue;
                // 先在真实表面内部挑出连续运动点，再把同一坐标用于另一后端。
                if (glm::length(glm::vec2(directions[i - 1] - directions[i + 1])) * float(size) > .5f ||
                    glm::length(glm::vec2(directions[i - size] - directions[i + size])) * float(size) > .5f) continue;
                high = magnitude;
                result.probe = {x, y};
            }
        }
    }
    require(result.probe.x >= 0, "no coherent moving surface was present on the rendered Vampire");
    const auto pixel = result.probe.y * size + result.probe.x;
    result.motion = glm::vec2(directions.at(pixel)) * float(size);
    require(validity.at(pixel).r == 1.f && glm::length(result.motion) > 1.f,
        "the real Vampire retained bind-pose or zero velocity");
    const auto colors = readPixels(*moving.color);
    const auto normals = readPixels(*moving.sceneNormalRoughness);
    result.toon = glm::vec3(colors.at(pixel));
    result.depth = sampleSceneDepth(context, assets, *moving.sceneDepth, result.probe, beginFrame, endFrame, readPixel).foreground;
    require(result.depth > 0.f && result.depth < 1.f, "the selected Vampire surface did not write depth");
    unsigned movedColor = 0;
    for (std::size_t i = 0; i < colors.size(); ++i)
        if (validity[i].r == 1.f && glm::length(glm::vec2(directions[i])) * float(size) > 1.f &&
            glm::length(glm::vec3(initialColors[i] - colors[i])) > .025f) ++movedColor;
    std::cout << backend << " Vampire moving color pixels " << movedColor << ", speed px "
              << result.motion.x << ',' << result.motion.y << '\n';
    require(movedColor > 40, "Vampire color did not update on the moving surface");
    const auto paused = draw(renderer, scene);
    const auto pausedMotion = glm::vec2(readPixel(*paused.sceneVelocity, result.probe.x, result.probe.y)) * float(size);
    require(glm::length(pausedMotion) < 1e-4f &&
        readPixel(*paused.sceneVelocityValidity, result.probe.x, result.probe.y).r == 1.f,
        "pausing the Vampire retained last frame's motion");

    auto movingGround = captureGround(colors, normals);
    // 仅比较两帧中都可见的地板，避免角色遮挡本身被误计为投影移动。
    for (std::size_t i = 0; i < initialGround.visible.size(); ++i) {
        const bool groundInBoth = initialGround.visible[i] && movingGround.visible[i];
        initialGround.shadow[i] = groundInBoth && initialGround.shadow[i];
        movingGround.shadow[i] = groundInBoth && movingGround.shadow[i];
    }
    result.initialShadow = std::move(initialGround.shadow);
    result.movingShadow = std::move(movingGround.shadow);
    const auto initialShadowPixels = std::count(result.initialShadow.begin(), result.initialShadow.end(), true);
    const auto movingShadowPixels = std::count(result.movingShadow.begin(), result.movingShadow.end(), true);
    const auto movedShadow = changedShadowPixels(result.initialShadow, result.movingShadow);
    std::cout << backend << " Vampire shadow .500 -> .625 on common visible ground: " << initialShadowPixels
              << " -> " << movingShadowPixels << ", differing pixels " << movedShadow << '\n';
    require(initialShadowPixels > 15 && movingShadowPixels > 15 && movedShadow > 30,
        "Vampire ground shadow did not follow the current pose");
    for (auto* mesh : shape)
        require(mesh->setMaterialOverride("shadingModel", ShadingModel::Lit), "could not switch to Lit on the same tick");
    const auto lit = draw(renderer, scene);
    result.lit = glm::vec3(readPixel(*lit.color, result.probe.x, result.probe.y));
    const auto litColors = readPixels(*lit.color);
    unsigned changed = 0;
    for (std::size_t i = 0; i < litColors.size(); ++i)
        if (validity[i].r == 1.f && glm::length(glm::vec2(directions[i])) * float(size) > .15f &&
            glm::length(glm::vec3(colors[i] - litColors[i])) > .025f) ++changed;
    require(changed > 40, "too little of the moving Vampire changed between Lit and Toon");
    for (auto* mesh : shape)
        require(mesh->setMaterialOverride("shadingModel", ShadingModel::Toon), "could not restore Toon before saving");

    struct TemporaryProject {
        std::filesystem::path path;
        ~TemporaryProject() { std::error_code error; std::filesystem::remove(path, error); }
    } saved{std::filesystem::temp_directory_path() /
        (std::string("render-engine-vampire-") + backend + '-' +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".renderproj")};
    require(document.save(saved.path), "Vampire project could not save");
    AssetManager reopenedAssets(context, ".");
    Scene reopened("Vampire reloaded");
    require(createViewerFloor(reopened, reopenedAssets), "could not rebuild the preset floor");
    setPreset(reopened);
    ProjectDocument reopenedDocument(reopened, reopenedAssets, "character-parity");
    require(reopenedDocument.open(saved.path), "Vampire project did not reopen from source");
    const auto newRoot = reopened.getRootChildren().back()->getId();
    const auto* player = reopened.modelPlayback(newRoot);
    require(player && &player->asset() != asset.get() && player->asset().version.content == asset->version.content &&
        !player->state().sample.first && !player->state().playing &&
        reopened.setModelPlayback(newRoot, stateAt(.625)), "reopening did not create a fresh playable version");
    Renderer afterReload(context, reopenedAssets);
    afterReload.resize(size, size);
    const auto reopenedFrame = draw(afterReload, reopened);
    const auto reloadedColor = glm::vec3(readPixel(*reopenedFrame.color, result.probe.x, result.probe.y));
    const auto reloadedDepth = sampleSceneDepth(context, reopenedAssets, *reopenedFrame.sceneDepth, result.probe,
        beginFrame, endFrame, readPixel).foreground;
    const float reloadedValidity = readPixel(*reopenedFrame.sceneVelocityValidity, result.probe.x, result.probe.y).r;
    require(glm::length(reloadedColor - result.toon) < .012f && std::abs(reloadedDepth - result.depth) < .00002f &&
        reloadedValidity == 0.f,
        "reloading changed saved Toon coverage or inherited stale velocity");

    std::cout << backend << " Vampire source seconds 0.625, probe " << result.probe.x << ',' << result.probe.y
              << ", depth " << result.depth << ", speed px " << result.motion.x << ',' << result.motion.y
              << ", Toon/Lit/reloaded red " << result.toon.r << '/' << result.lit.r << '/' << reloadedColor.r
              << ", Lit/Toon changed pixels " << changed
              << ", paused speed px " << glm::length(pausedMotion) << ", reload velocity validity " << reloadedValidity << '\n';
    return result;
}

void verifyRigidVelocity(const char* backend, RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    Camera camera({0, 0, 3});
    auto input = display_tests::createEdgeScene(assets);
    input.historyKey = 1;
    input.instances.front().key = InstanceKey{1, 0};
    RenderFrameOptions options;
    const auto draw = [&] {
        beginFrame();
        auto frame = renderer.renderFrame(input, camera, options);
        endFrame();
        require(frame.color, "velocity request lost scene HDR");
        return frame;
    };
    const auto disabled = draw();
    require(!disabled.sceneVelocity && !disabled.sceneVelocityValidity && renderer.getRenderTargetPoolStats().acquireCount == 0,
        "disabled velocity allocated or exported textures");
    const auto check = [&](glm::vec2 expectedPixels, bool valid) {
        const auto frame = draw();
        require(frame.sceneVelocity && frame.sceneVelocityValidity && frame.sceneVelocity->desc().format == TextureFormat::RG16_Float,
            "missing velocity attachments");
        const auto samples = sampleFrameTexture(context, assets, *frame.sceneVelocity, {14, 24}, beginFrame, endFrame, readPixel);
        const glm::vec2 actual = glm::vec2(samples.foreground) * static_cast<float>(extent);
        require(glm::length(actual - expectedPixels) < .002f && glm::vec2(samples.background) == glm::vec2(0),
            "incorrect screen-space velocity");
        require(readPixel(*frame.sceneVelocityValidity, 14, 24).r == float(valid) && readPixel(*frame.sceneVelocityValidity, 2, 2).r == 0.f,
            "incorrect velocity validity");
        std::cout << "Rigid velocity " << backend << " pixels=(" << actual.x << ',' << actual.y << ") valid=" << valid << '\n';
    };
    options.exportSceneVelocity = true;
    check({0, 0}, false);
    input.instances[0].previousWorldMatrix = glm::mat4(1);
    options.jitterPixels = {.45f, -.35f};
    check({0, 0}, true);
    const float pixelSize = 6.f * std::tan(glm::radians(22.5f)) / extent;
    input.instances[0].worldMatrix = glm::translate(glm::mat4(1), glm::vec3(pixelSize, -pixelSize, 0));
    options.jitterPixels = {-.25f, .5f};
    check({1, -1}, true);
    // 前方新生物体应遮住后方的有效速度。相同物体改成裁掉的遮罩后，后方应重新可见。
    auto occluder = input.instances[0];
    occluder.key = InstanceKey{2, 0};
    occluder.previousWorldMatrix.reset();
    occluder.worldMatrix = glm::translate(glm::mat4(1), glm::vec3(0, 0, .2f));
    input.instances.push_back(occluder);
    check({0, 0}, false);
    auto masked = std::make_shared<MaterialAsset>(*occluder.materialAsset);
    masked->material.alphaMode = MaterialAlphaMode::Mask;
    masked->material.opacity = .1f;
    input.instances.back().materialAsset = masked;
    check({1, -1}, true);
    options.resetMotionHistory = true;
    check({0, 0}, false);
    options.resetMotionHistory = false;
    options.exportSceneDepth = true;
    input.instances.pop_back();
    // 旋转使三角形各顶点的 w 不同。用深度还原同一表面点，分别投影其当前和前一姿态。
    auto& rigid = input.instances.front();
    rigid.worldMatrix = glm::rotate(glm::mat4(1), glm::radians(-35.f), glm::vec3(0, 1, 0));
    draw();
    rigid.previousWorldMatrix = rigid.worldMatrix;
    rigid.worldMatrix = glm::rotate(glm::mat4(1), glm::radians(25.f), glm::vec3(0, 1, 0));
    const auto tilted = draw();
    const glm::ivec2 probe(14, 24);
    require(tilted.previousStableView && tilted.sceneDepth && tilted.sceneVelocity && tilted.sceneVelocityValidity,
        "tilted velocity fixture unavailable");
    const auto raw = sampleSceneDepth(context, assets, *tilted.sceneDepth, probe, beginFrame, endFrame, readPixel);
    const auto point = tilted.worldPositionFromDepth(probe, raw.foreground);
    require(point.has_value(), "tilted probe missed the triangle");
    const auto local = glm::inverse(rigid.worldMatrix) * glm::vec4(*point, 1);
    const auto current = tilted.view.viewProjection() * glm::vec4(*point, 1);
    const auto previous = tilted.previousStableView->viewProjection() * *rigid.previousWorldMatrix * local;
    const glm::vec2 expected = .5f * extent * (glm::vec2(current) / current.w - glm::vec2(previous) / previous.w);
    const auto motion = sampleFrameTexture(context, assets, *tilted.sceneVelocity, probe, beginFrame, endFrame, readPixel);
    const auto measured = float(extent) * glm::vec2(motion.foreground);
    require(glm::length(measured - expected) < .005f && readPixel(*tilted.sceneVelocityValidity, probe.x, probe.y).r == 1.f,
        "velocity did not track the same tilted surface point");
    std::cout << "Tilted rigid velocity " << backend << " pixels=(" << measured.x << ',' << measured.y
              << ") expected=(" << expected.x << ',' << expected.y << ")\n";
    options.sceneSamples = 4;
    const auto msaa = draw();
    require((msaa.sceneVelocity != nullptr) == (msaa.sceneSamples == 1) &&
        (msaa.sceneVelocityValidity != nullptr) == (msaa.sceneSamples == 1), "MSAA exported inconsistent velocity");
}

void verifyMsaa(const char* backend, RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    auto input = display_tests::createEdgeScene(assets);
    require(input.instances.front().meshResource != nullptr, "backend could not upload the MSAA fixture");
    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.clearColor = glm::vec4(0.0f);
    options.display.enabled = true;
    const auto draw = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        require(frame.color && frame.displayColor && frame.color->desc().samples == 1 &&
            frame.displayColor->desc().samples == 1, "backend did not export single-sampled frame colors");
        endFrame();
        return frame;
    };
    const auto hasFractionalCoverage = [&](const Texture2D& color, float solid) {
        for (int x = 19; x <= 28; ++x) {
            const auto pixel = readPixel(color, x, 32);
            if (pixel.r > .05f && pixel.r < solid - .05f) return true;
        }
        return false;
    };
    const auto baseline = draw();
    require(!baseline.sceneDepth && baseline.sceneSamples == 1 && baseline.sceneAttachmentBytes == extent * extent * 36 &&
        !hasFractionalCoverage(*baseline.color, 3.0f), "invalid single-sample baseline");

    std::uint32_t best = 1;
    options.exportSceneDepth = true;
    for (std::uint32_t requested : {1u, 2u, 4u}) {
        const auto support = querySceneAttachmentSupport(context, requested);
        std::cout << "Scene attachment support " << backend << " samples=" << requested
                  << " RGBA32_Float=" << (support.hdrColor ? "yes" : "no")
                  << " D24_UNorm_S8_UInt=" << (support.depthStencil ? "yes" : "no") << '\n';
        if (requested == 1) {
            require(support.hdrColor && support.depthStencil, "single-sample queries disagree with rendered baseline");
            verifySceneDepth(backend, context, assets, draw(), beginFrame, endFrame, readPixel);
            continue;
        }
        if (support.hdrColor && support.depthStencil) best = requested;
        options.sceneSamples = requested;
        const auto frame = draw();
        require(frame.sceneSamples == best, "scene did not select the best shared attachment sample count");
        require((frame.sceneDepth != nullptr) == (best == 1), "depth export disagrees with actual scene samples");
        require(frame.sceneSampleFallback == (best == requested ? SceneSampleFallback::None :
            SceneSampleFallback::UnsupportedAttachments), "incorrect MSAA capability fallback reason");
        const auto bytes = baseline.sceneAttachmentBytes * (best == 1 ? 1 : 1 + best);
        require(frame.sceneAttachmentBytes == bytes, "multisampled attachment estimate is wrong");
        require(std::abs(readPixel(*frame.color, 14, 24).r - 3.0f) < .001f &&
            std::abs(readPixel(*frame.color, 2, 2).r) < .001f, "MSAA changed the sampled solid colors");
        if (best > 1) require(hasFractionalCoverage(*frame.color, 3.0f), "MSAA did not resolve partial edge coverage");
    }
    if (best == 1) {
        std::cout << "Scene MSAA coverage skipped: backend exposes only 1x for the scene formats.\n";
        return;
    }

    const auto original = input.instances.front().materialAsset;
    auto cutout = std::make_shared<MaterialAsset>(*original);
    cutout->material.alphaMode = MaterialAlphaMode::Mask;
    cutout->material.opacity = .25f;
    input.instances.front().materialAsset = cutout;
    auto frame = draw();
    require(std::abs(readPixel(*frame.color, 14, 24).r) < .001f, "MSAA lost alpha mask discard");
    cutout->material.opacity = .75f;
    frame = draw();
    require(std::abs(readPixel(*frame.color, 14, 24).r - 3.0f) < .001f &&
        hasFractionalCoverage(*frame.color, 3.0f), "MSAA did not resolve the accepted alpha mask edge");
    auto blended = std::make_shared<MaterialAsset>(*original);
    blended->material.alphaMode = MaterialAlphaMode::Blend;
    blended->material.opacity = .5f;
    input.instances.front().materialAsset = blended;
    frame = draw();
    require(std::abs(readPixel(*frame.color, 14, 24).r - 1.5f) < .001f &&
        hasFractionalCoverage(*frame.color, 1.5f), "MSAA changed transparent blending or lost transparent edge coverage");
    input.instances.front().materialAsset = original;

    PointLight hidden(glm::vec3(-.7f, -.35f, -.4f), glm::vec3(1.0f, 0.0f, 0.0f), 0.0f);
    PointLight visible(glm::vec3(.32f, .32f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), 0.0f);
    input.pointLights = {&hidden, &visible};
    options.bloom.enabled = true;
    frame = draw();
    const auto bloomSolid = readPixel(*frame.color, 14, 24);
    const auto bloomBackground = readPixel(*frame.color, 40, 40);
    const auto bloomNextToMarker = readPixel(*frame.color, 44, 40);
    const auto bloomAtOccludedMarker = readPixel(*frame.color, 15, 24);
    require(bloomSolid.r > 3.01f, "MSAA Bloom did not consume the resolved emissive mask");
    options.debugLightMarkers = true;
    frame = draw();
    const auto visibleMarker = readPixel(*frame.color, 40, 40);
    require(glm::length(readPixel(*frame.color, 15, 24) - bloomAtOccludedMarker) < .02f &&
        visibleMarker.g - bloomBackground.g > .5f &&
        glm::length(readPixel(*frame.color, 44, 40) - bloomNextToMarker) < .02f,
        "MSAA debug markers lost scene depth or changed nearby Bloom");
    options.display.antiAliasing = DisplayAntiAliasing::FXAA;
    frame = draw();
    require(frame.sceneSamples == best && frame.color->desc().debugName == "post/bloom:color0" &&
        frame.displayColor->desc().debugName == "display/fxaa:color0", "MSAA, Bloom and FXAA did not compose");

    options.debugLightMarkers = false;
    options.bloom.enabled = false;
    renderer.resize(48, 40);
    frame = draw();
    require(frame.sceneSamples == best && frame.color->width() == 48 && frame.color->height() == 40,
        "MSAA did not survive resize");
    options.sceneSamples = 1;
    require(draw().sceneSamples == 1, "switching back to 1x retained multisample attachments");
}

void verifyPixelRadial(Renderer& renderer, Scene& scene, Camera& camera, RenderFrameOptions options,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    // 在同一张 97×61 查看器画面上，依次测量四边形中心、向右和向上各五像素处，以及视口四角。
    const std::array<glm::ivec2, 7> probes{{{61,42}, {66,42}, {61,47}, {0,0}, {96,0}, {0,60}, {96,60}}};
    options.bloom.enabled = false;
    options.clearColor.a = .375f;
    const auto capture = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        require(frame.color && frame.color->width() == 97 && frame.color->height() == 61, "incorrect radial HDR target");
        endFrame();
        std::array<glm::vec4, 7> hdr{};
        for (std::size_t i = 0; i < probes.size(); ++i) hdr[i] = readPixel(*frame.color, probes[i].x, probes[i].y);
        return hdr;
    };
    const auto raw = capture();
    options.effect = PostProcessEffect::RadialBlur;
    auto& radial = options.radialBlur;
    radial.centerUV = {61.5f / 97.0f, 42.5f / 61.0f};
    radial.strength = 0.0f;
    auto& filter = radial.pixelFilter;
    filter.enabled = true;
    require(capture() == raw, "zero pixel radial strength changed the HDR image probes");
    radial.strength = 1.0f;
    filter.maxLengthPx = 4.0f;
    filter.outerRadiusPx = 10.0f;
    // 半径为 5 时，smoothstep(0,10,5) 为 0.5，长度上限为 4 像素的射线实际移动 2 像素。
    // 沿任一坐标轴双线性采样时，红色通道为 8 的四边形所占权重为 clamp(offsetPx - 1, 0, 1)。
    struct Case { RadialSampleCount taps; float meanCoverage; };
    for (const auto& row : {Case{RadialSampleCount::Four, .375f}, Case{RadialSampleCount::Ten, .3f},
                            Case{RadialSampleCount::Sixteen, .28125f}}) {
        filter.samples = row.taps;
        const auto hdr = capture();
        const float expected = raw[1].r + (raw[0].r - raw[1].r) * .5f * row.meanCoverage;
        std::cout << "pixel radial 97x61 taps=" << static_cast<int>(row.taps)
                  << " right=" << hdr[1].r << " above=" << hdr[2].r << " expected=" << expected << '\n';
        require(std::abs(hdr[0].r - raw[0].r) < .003f && std::abs(hdr[1].r - expected) < .003f &&
            std::abs(hdr[2].r - expected) < .003f, "pixel radial length, fade or tap count changed");
    }
    filter.innerRadiusPx = 5.5f;
    const auto protectedCore = capture();
    require(protectedCore[1] == raw[1] && protectedCore[2] == raw[2], "inner radius blurred protected pixels");

    filter.innerRadiusPx = filter.outerRadiusPx = 0.0f;
    filter.maxLengthPx = 128.0f;
    filter.samples = RadialSampleCount::Ten;
    const auto corners = capture();
    // 四条射线终点均为偏离中心的亮纹素。源像素权重为 1/2，其余十次采样各占 0.05。
    // 最后一次采样完全落在亮纹素上。右侧两条射线倒数第二次采样的亮纹素贡献分别为 0.4 和 0.5。
    const float cornerWeights[]{.05f, .07f, .05f, .075f};
    for (std::size_t i = 0; i < 4; ++i) {
        const auto corner = i + 3;
        const float expected = raw[corner].r + (raw[0].r - raw[corner].r) * cornerWeights[i];
        require(std::abs(corners[corner].r - expected) < .003f, "incorrect rectangular radial corner sample");
    }
    filter.maxLengthPx = 0.0f;
    require(capture() == raw, "zero radial length changed the HDR RGBA probes");
    filter.maxLengthPx = 128.0f;
    filter.sourceWeight = 1.0f;
    require(capture() == raw, "full radial source weight changed the HDR probes");
}

void verifyPixelRipple(Renderer& renderer, Scene& scene, Camera& camera, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    RenderFrameOptions options;
    options.clearColor = glm::vec4(.03f, .07f, .11f, .375f);
    options.bloom.enabled = false;
    const auto capture = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && frame.color->width() == 97 && frame.color->height() == 61, "missing rectangular Ripple HDR");
        return std::array<glm::vec4, 3>{readPixel(*frame.color, 61, 42), readPixel(*frame.color, 66, 42),
            readPixel(*frame.color, 61, 47)};
    };
    const auto raw = capture();
    options.effect = PostProcessEffect::Ripple;
    auto& ripple = options.pixelRipple;
    ripple.enabled = true;
    ripple.centerUV = {61.5f / 97, 42.5f / 61};
    ripple.startTimeSeconds = 10;
    ripple.radiusPx = 10;
    ripple.wavelengthPx = 8;
    ripple.speedPxPerSecond = 8;
    ripple.amplitudePx = 4;
    options.time = 9;
    require(capture() == raw, "Ripple moved pixels before its start");
    options.time = 10.03125f; // 波前位于 0.25 像素处，尚未到达两个轴向采样点。
    require(capture() == raw, "Ripple displaced pixels ahead of its front");
    // t=10.875 时波前位于 7 像素处。在半径 5 像素处，sin(-π/2)=-1，衰减系数为 1/2，
    // 因此两个轴向采样点都向内移动 2 个源纹素，落在自发光四边形上。
    options.time = 10.875f;
    const auto wave = capture();
    require(raw[0].r > 7.9f && raw[1].r < .1f && raw[2].r < .1f && wave[0] == raw[0] &&
        glm::length(wave[1] - raw[0]) < .003f && glm::length(wave[2] - raw[0]) < .003f,
        "Ripple changed its center or displaced equal pixel radii differently");
    options.time += 1000.0f;
    require(capture() == wave, "Ripple phase changed after an integral number of wavelengths");
    ripple.amplitudePx = 3;
    const auto halfTexel = capture();
    // 沿两个轴分别偏移 1.5 像素时，采样点恰好落在明暗边缘的中点。
    require(glm::length(halfTexel[1] - .5f * (raw[1] + raw[0])) < .003f &&
        glm::length(halfTexel[2] - .5f * (raw[2] + raw[0])) < .003f, "incorrect pixel Ripple radial attenuation");
    std::cout << "pixel Ripple 97x61 red: center=" << wave[0].r << " right=" << wave[1].r
              << " above=" << wave[2].r << " beforeFront=" << raw[1].r
              << " halfTexelRight=" << halfTexel[1].r << " halfTexelAbove=" << halfTexel[2].r << '\n';
    ripple.amplitudePx = 0;
    require(capture() == raw, "zero Ripple amplitude changed HDR RGBA");
    ripple.amplitudePx = 4;
    ripple.radiusPx = 5;
    require(capture() == raw, "Ripple displaced pixels at its outer radius");
}

void verifyTinyBloom(Renderer& renderer, Scene& emitterScene, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    // 将相机对准查看器四边形内部，使其 (8, 3, 0.5) 的自发光颜色也能覆盖宽高比为 17:1 的视口。
    Camera camera(glm::vec3(.53f, .47f, .5f));
    camera.setVerticalFov(1.0f);
    struct Case { int width, height, levels; };
    for (const Case size : {Case{1, 1, 1}, Case{2, 2, 1}, Case{5, 3, 2}, Case{17, 1, 4}, Case{1, 17, 4}}) {
        renderer.resize(size.width, size.height);
        RenderFrameOptions options;
        const auto capture = [&](bool bloom) {
            options.bloom.enabled = bloom;
            beginFrame();
            const auto frame = renderer.renderFrame(emitterScene, camera, options);
            endFrame();
            require(frame.color && frame.color->width() == size.width && frame.color->height() == size.height,
                "incorrect tiny Bloom frame size");
            return glm::vec3(readPixel(*frame.color, size.width / 2, size.height / 2));
        };
        const auto source = capture(false);
        const auto scenePasses = renderer.getLastRenderGraphStats().passCount;
        const auto composite = capture(true);
        // 每一级归一化滤波都保持常量场。强度为 1 时，合成阶段恰好叠加一次该常量。
        require(glm::length(source - glm::vec3(8, 3, .5f)) < .003f &&
            glm::length(composite - 2.0f * source) < .003f, "tiny Bloom changed constant-field gain");
        const auto& stats = renderer.getLastRenderGraphStats();
        require(stats.passCount == scenePasses + 2 * size.levels && stats.skippedPassCount == 0 &&
            stats.failedPassCount == 0, "tiny Bloom pyramid scheduled the wrong number of levels");
    }
}

void verifySceneHighlights(Renderer& renderer, Scene& scene, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    // 在 2×2 用例中，相机让查看器四边形的左下角落在画面中心。
    renderer.resize(2, 2);
    Camera camera(glm::vec3(.38f, .30f, .3f));
    RenderFrameOptions options;
    options.bloom.enabled = true;
    options.display.enabled = true;
    const auto capture = [&](int x, int y) {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && frame.displayColor, "missing scene highlights frame");
        return glm::vec3(readPixel(*frame.color, x, y));
    };
    options.bloom.source = BloomSource::SceneHighlights;
    options.bloom.highlights = {2.0f, 0.0f};
    const glm::vec3 emitter(8.0f, 3.0f, .5f);
    const float luminance = glm::dot(emitter, glm::vec3(.2126f, .7152f, .0722f));
    // 恰有一个源纹素超过阈值。若先求平均再提取高亮，结果就会是零。
    const glm::vec3 halo = .25f * emitter * (1.0f - 2.0f / luminance);
    require(glm::length(capture(0, 0) - halo) < .003f && glm::length(capture(1, 1) - (emitter + halo)) < .003f,
        "scene highlights did not extract per sample or preserve hue");

    // 将四边形移出视野。场景清除色的材质自发光分量为零。
    renderer.resize(97, 61);
    camera = Camera(glm::vec3(10, 10, 3));
    options.clearColor = glm::vec4(1);
    options.bloom.source = BloomSource::EmissiveMask;
    require(glm::length(capture(0, 0) - glm::vec3(1)) < .003f, "mask mode bloomed a non-emissive clear color");
    options.bloom.source = BloomSource::SceneHighlights;
    options.bloom.highlights = {1.0f, .5f};
    options.effect = PostProcessEffect::Afterimage;
    // 输入亮度等于阈值时，二次软过渡项的贡献为半宽的 1/4，与显示曝光无关。
    require(glm::length(capture(0, 0) - glm::vec3(1.125f)) < .003f, "incorrect soft-knee midpoint");
    options.display.exposure = 4.0f;
    require(glm::length(capture(0, 0) - glm::vec3(1.125f)) < .003f, "exposure changed scene highlights HDR");
    options.bloom.highlights.knee = 0.0f;
    require(glm::length(capture(0, 0) - glm::vec3(1)) < .003f, "hard threshold retained soft-knee motion history");
    options.bloom.highlights.threshold = 0.0f;
    require(glm::length(capture(0, 0) - glm::vec3(2)) < .003f, "zero threshold lost non-emissive HDR");
    options.clearColor = glm::vec4(2, 2, 2, 1);
    // 本帧 HDR 值为 4。高亮提取不变时，运动模糊保留上一帧 HDR 值 2 的 90%。
    const auto accumulated = capture(0, 0);
    require(glm::length(accumulated - glm::vec3(2.2f)) < .003f, "scene highlights did not reuse motion history");
    options.bloom.source = BloomSource::EmissiveMask;
    const auto reset = capture(0, 0);
    require(glm::length(reset - glm::vec3(2)) < .003f, "mask mode retained scene highlights motion history");
    std::cout << "Bloom motion HDR red: accumulated=" << accumulated.r << " sourceChanged=" << reset.r << '\n';
}

void verifyCameraHistory(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixel& readPixel) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    RenderFrameInput input;
    input.historyKey = 1;
    RenderFrameOptions options;
    options.effect = PostProcessEffect::Afterimage;
    options.bloom.enabled = false;
    std::optional<Camera> camera(std::in_place);
    const auto id = camera->getView(1.f).cameraId;
    Camera copied = *camera;
    Camera moved = std::move(copied);
    const auto copyId = copied.getView(1.f).cameraId;
    const auto movedId = moved.getView(1.f).cameraId;
    require(id && copyId && movedId && id != copyId && movedId != copyId && movedId != id,
        "constructed cameras must have distinct identities");
    moved.setPosition(glm::vec3(3, 2, 1));
    copied = moved;
    *camera = std::move(copied);
    require(camera->getView(1.f).cameraId == id && copied.getView(1.f).cameraId == copyId &&
        camera->position() == glm::vec3(3, 2, 1), "camera assignment lost the destination identity or pose");
    std::optional<CameraView> previousView;
    using Status = ViewHistoryStatus;
    const auto captureRed = [&](float red, Status expectedStatus) {
        options.clearColor.r = red;
        beginFrame();
        const auto frame = renderer.renderFrame(input, *camera, options);
        endFrame();
        require(frame.color && frame.viewHistoryStatus == expectedStatus &&
            frame.previousStableView.has_value() == (expectedStatus == Status::Continuous), "incorrect camera history status");
        if (!input.historyKey && options.useHaltonJitter) require(frame.jitterPixels == glm::vec2(0), "untracked world advanced jitter");
        previousView = frame.previousStableView;
        return readPixel(*frame.color, 0, 0).r;
    };
    require(std::abs(captureRed(0.f, Status::FirstFrame)) < .001f, "unexpected initial camera history");
    // 同一相机从黑变红，首次混合保留 10% 当前色。
    const float accumulated = captureRed(1.f, Status::Continuous);
    require(std::abs(accumulated - .1f) < .001f, "same camera did not reuse history");
    camera.emplace(glm::vec3(3, 2, 1)); // 在相同的存储位置，以完全相同的姿态重新构造。
    const float rebuilt = captureRed(2.f, Status::CameraChanged);
    std::cout << "Camera motion HDR red: accumulated=" << accumulated << " rebuilt=" << rebuilt << '\n';
    require(std::abs(rebuilt - 2.f) < .001f, "new camera inherited history at a reused address");

    // 两个视口在同一设备帧内提交同一份模拟快照和同一台相机。
    beginFrame();
    options.viewId = {1, 1};
    options.clearColor.r = 0.f;
    const auto firstViewport = renderer.renderFrame(input, *camera, options);
    require(firstViewport.color, "first viewport has no HDR output");
    options.viewId = {2, 1};
    camera->setPosition({4, 2, 1});
    options.clearColor.r = 4.f;
    const auto second = renderer.renderFrame(input, *camera, options);
    endFrame();
    require(second.color && !second.previousStableView, "second viewport inherited a previous view");
    const float switched = readPixel(*second.color, 0, 0).r;
    const float continued = captureRed(2.f, Status::Continuous);
    options.viewId = {1, 1};
    const float returned = captureRed(6.f, Status::Continuous);
    require(std::abs(returned - 6.f) < .001f && previousView->viewProjection() == firstViewport.view.viewProjection() &&
        previousView->viewProjection() != second.view.viewProjection(), "returning viewport mixed camera or afterimage histories");
    options.viewId = {2, 1};
    options.viewId.generation++;
    const float recycled = captureRed(0.f, Status::GenerationChanged);
    renderer.releaseViewHistory({2, 1});
    captureRed(0.f, Status::Continuous);
    renderer.releaseViewHistory(options.viewId);
    captureRed(0.f, Status::FirstFrame);
    options.viewId = {1, 1};
    captureRed(0.f, Status::Continuous);
    std::cout << "Viewport motion HDR red: switched=" << switched << " continued=" << continued
              << " recycled=" << recycled << '\n';
    require(std::abs(switched - 4.f) < .001f && std::abs(continued - 3.8f) < .001f &&
        std::abs(recycled) < .001f, "viewport slot or generation did not isolate motion history");
    ++input.historyKey;
    captureRed(0.f, Status::WorldChanged);
    input.historyKey = 0;
    options.useHaltonJitter = true;
    captureRed(0.f, Status::UntrackedWorld);
    options.resetMotionHistory = true;
    captureRed(0.f, Status::UntrackedWorld);
}

void verifyTransientAttachments(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    RenderTargetPool pool(context);
    RenderGraph graph(&pool);
    RenderTargetDesc desc;
    desc.debugName = "graph MRT";
    desc.width = 13;
    desc.height = 7;
    desc.colors.resize(2);
    desc.colors[0].clearColor = {2, 0, 0, 1};
    desc.colors[1].clearColor = {0, 3, 0, 1};
    desc.colors[1].resolveDestination = true;
    desc.depth.enabled = true;
    const auto mrt = graph.createTransientFramebuffer("mrt", desc);
    require(mrt.colors.size() == 2 && mrt.depth.isValid(), "missing MRT graph views");
    const auto red = mrt.colors[0], green = mrt.colors[1];
    desc.debugName = "graph depth only";
    desc.colors.clear();
    const auto shadow = graph.createTransientFramebuffer("shadow", desc);
    require(shadow.colors.empty() && shadow.depth.isValid(), "missing depth-only graph view");

    require(!graph.framebufferTarget(mrt.framebuffer), "framebuffer allocated before graph execution");
    const auto clear = [&](RenderGraphFramebufferHandle framebuffer) {
        auto* target = graph.framebufferTarget(framebuffer);
        require(target && context.beginRendering(target->framebuffer()), "transient framebuffer clear failed");
        context.endRendering();
        return RenderGraphPassResult::Success;
    };
    bool writeMrt = true;
    graph.addPass("clear MRT", {{red, TextureAccess::ColorAttachment}, {green, TextureAccess::ColorAttachment},
        {mrt.depth, TextureAccess::DepthAttachment}}, [&](RenderContext*) {
        if (!writeMrt) return RenderGraphPassResult::Skipped;
        auto* target = graph.framebufferTarget(mrt.framebuffer);
        require(target && target == graph.getRenderTarget(red) && target == graph.getRenderTarget(green) && target == graph.getRenderTarget(mrt.depth) &&
            target->depthTexture() == graph.getTexture(mrt.depth), "MRT views did not share the framebuffer");
        return clear(mrt.framebuffer);
    });
    graph.addPass("clear depth only", {{shadow.depth, TextureAccess::DepthAttachment}}, [&](RenderContext*) {
        require(graph.framebufferTarget(shadow.framebuffer) != graph.framebufferTarget(mrt.framebuffer), "depth targets alias");
        return clear(shadow.framebuffer);
    });
    const auto execute = [&] {
        beginFrame();
        require(graph.execute(&context), "invalid transient attachment graph");
        endFrame();
    };
    execute();
    require(graph.wasWritten(red) && graph.wasWritten(green) && graph.wasWritten(mrt.depth) &&
        graph.wasWritten(shadow.depth) && graph.stats().transientResourceCount == 4 &&
        graph.stats().transientAllocationCount == 2, "incorrect transient contents or allocation count");
    require(glm::length(readPixel(*graph.getTexture(red), 6, 3) - glm::vec4(2, 0, 0, 1)) < .001f &&
        glm::length(readPixel(*graph.getTexture(green), 6, 3) - glm::vec4(0, 3, 0, 1)) < .001f,
        "MRT handles read the wrong attachment pixels");
    const auto alias = graph.importTexture("red alias", *graph.getTexture(red), true);
    require(alias == red && graph.importTexture("depth alias", *graph.getTexture(shadow.depth)) == shadow.depth,
        "reimporting a transient attachment created a second graph identity");
    int aliasReads = 0;
    graph.addPass("sample alias", {{alias, TextureAccess::ShaderSample}}, [&](RenderContext*, const RenderGraphPassInputs& inputs) {
        require(inputs.sampledTexture(alias) == graph.getTexture(red), "alias sampled the wrong texture");
        ++aliasReads;
        return RenderGraphPassResult::Success;
    });
    graph.addPass("failed second slot", {{green, TextureAccess::ResolveDestination}},
        [](RenderContext*) { return RenderGraphPassResult::Failed; });
    execute();
    require(graph.wasWritten(red) && !graph.wasWritten(green) && graph.wasWritten(mrt.depth) &&
        graph.wasWritten(shadow.depth) && pool.stats().acquireCount == 2 && pool.stats().inUseTargets == 2,
        "one view invalidated its siblings or duplicated a lease");
    writeMrt = false;
    execute();
    require(aliasReads == 1 && !graph.wasWritten(alias) && graph.stats().importedResourceCount == 0,
        "reimporting a transient as initialized allowed reading previous execution contents");
    graph.addPass("overlapping alias", {{alias, TextureAccess::ShaderSample}, {red, TextureAccess::ColorAttachment}},
        [](RenderContext*) { return RenderGraphPassResult::Success; });
    require(!graph.execute(&context), "reimporting an attachment bypassed overlap validation");
    graph.clear();
    require(pool.stats().inUseTargets == 0 && !graph.getRenderTarget(green) && !graph.getTexture(shadow.depth),
        "clear retained a framebuffer lease or an attachment view");
    const auto next = graph.createTransientFramebuffer("next depth", desc);
    require(graph.execute(&context) && next.framebuffer.index == mrt.framebuffer.index &&
        graph.framebufferTarget(next.framebuffer) && !graph.framebufferTarget(mrt.framebuffer),
        "stale framebuffer resolved after slot reuse");
    graph.clear();
    const auto used = graph.createTransientFramebuffer("used depth", desc);
    const auto unused = graph.createTransientFramebuffer("unused depth", desc);
    const auto acquisitions = pool.stats().acquireCount;
    graph.addPass("clear used depth", {{used.depth, TextureAccess::DepthAttachment}},
        [&](RenderContext*) { return clear(used.framebuffer); });
    graph.addPass("clear unused depth", {{unused.depth, TextureAccess::DepthAttachment}},
        [&](RenderContext*) { return clear(unused.framebuffer); });
    const auto depthOutput = graph.exportTexture("used depth", {used.depth});
    beginFrame();
    const bool valid = graph.executeForOutputs(&context);
    endFrame();
    require(valid && graph.exportedTexture(depthOutput) && !graph.framebufferTarget(unused.framebuffer) &&
        graph.stats().culledPassCount == 1 && pool.stats().acquireCount == acquisitions + 1,
        "a culled framebuffer borrowed a pool target");
}

void verifyFramebufferLifetimes(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    RenderTargetPool pool(context);
    RenderGraph graph(&pool);
    RenderTargetDesc desc;
    desc.colors.resize(2);
    const auto make = [&](const char* name, float green) {
        desc.debugName = name;
        desc.colors[1].clearColor = {0, green, 0, 1};
        return graph.createTransientFramebuffer(name, desc);
    };
    const auto a = make("interval A", 1), b = make("interval B", 2), c = make("interval C", 3);
    const auto clear = [&](const RenderGraphFramebufferViews& views) {
        auto* target = graph.framebufferTarget(views.framebuffer);
        require(target && context.beginRendering(target->framebuffer()), "could not clear lifetime fixture");
        context.endRendering();
        return RenderGraphPassResult::Success;
    };
    RenderTarget* firstAllocation = nullptr;
    graph.addPass("produce A", {{a.colors[0], TextureAccess::ColorAttachment}, {a.colors[1], TextureAccess::ColorAttachment}},
        [&](RenderContext*) {
            firstAllocation = graph.framebufferTarget(a.framebuffer);
            require(pool.stats().inUseTargets == 1 && !graph.framebufferTarget(b.framebuffer), "borrowed B too early");
            return clear(a);
        });
    graph.addPass("read A and write B", {{a.colors[1], TextureAccess::ShaderSample},
        {b.colors[0], TextureAccess::ColorAttachment}, {b.colors[1], TextureAccess::ColorAttachment}},
        [&](RenderContext*, const RenderGraphPassInputs& inputs) {
            require(inputs.sampledTexture(a.colors[1]) == firstAllocation->colorTexture(1) &&
                graph.framebufferTarget(b.framebuffer) != firstAllocation && pool.stats().inUseTargets == 2,
                "overlapping MRTs shared an allocation");
            return clear(b);
        });
    graph.addPass("write C", {{c.colors[0], TextureAccess::ColorAttachment}, {c.colors[1], TextureAccess::ColorAttachment}},
        [&](RenderContext*) {
            require(!graph.framebufferTarget(a.framebuffer) && !graph.getTexture(a.colors[1]) &&
                graph.framebufferTarget(c.framebuffer) == firstAllocation, "C did not reuse the released group");
            return clear(c);
        });
    const auto outB = graph.exportTexture("B", {b.colors[1]}), outC = graph.exportTexture("C", {c.colors[1]});
    beginFrame();
    const bool valid = graph.executeForOutputs(&context);
    endFrame();
    require(valid && graph.exportedTexture(outB) && graph.exportedTexture(outC) && pool.stats().createCount == 2 &&
        pool.stats().reuseCount == 1 && pool.stats().inUseTargets == 2 && graph.stats().transientAllocationCount == 3,
        "unexpected framebuffer lifetimes or lease counts");
    require(std::abs(readPixel(*graph.exportedTexture(outB), 0, 0).g - 2.f) < .001f &&
        std::abs(readPixel(*graph.exportedTexture(outC), 0, 0).g - 3.f) < .001f, "exported MRT contents were overwritten");
    const auto reserved = graph.reservePass();
    const auto acquisitions = pool.stats().acquireCount;
    require(!graph.executeForOutputs(&context) && !graph.exportedTexture(outB) && !graph.exportedTexture(outC) &&
        !graph.framebufferTarget(b.framebuffer) && !graph.getTexture(c.colors[1]) && !pool.stats().inUseTargets &&
        pool.stats().acquireCount == acquisitions, "invalid re-entry kept old output leases or acquired a new target");
    require(graph.definePass(reserved, "complete reservation", {},
        [](RenderContext*) { return RenderGraphPassResult::Success; }), "failed to repair the graph");
    beginFrame();
    const bool recovered = graph.executeForOutputs(&context);
    endFrame();
    require(recovered && graph.exportedTexture(outB) && graph.exportedTexture(outC) &&
        pool.stats().acquireCount == acquisitions + 3 && pool.stats().createCount == 2 && pool.stats().inUseTargets == 2 &&
        std::abs(readPixel(*graph.exportedTexture(outC), 0, 0).g - 3.f) < .001f, "repaired graph did not publish its MRT");
    graph.clear();
    require(!pool.stats().inUseTargets && !graph.exportedTexture(outB), "clearing left an export lease active");
}

void verifyTransientAttachmentActions(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    RenderTargetPool pool(context);
    RenderTargetDesc desc;
    desc.debugName = "attachment store";
    desc.colors.resize(2);
    desc.colors[0].clearColor = {2, 0, 0, 1};
    desc.colors[1].clearColor = {0, 3, 0, 1};
    desc.depth.enabled = true;
    for (const auto store : {AttachmentStoreAction::Discard, AttachmentStoreAction::Store}) {
        desc.colors[1].storeAction = desc.depth.storeAction = store;
        RenderGraph graph(&pool);
        const auto attachments = graph.createTransientFramebuffer("store fixture", desc);
        const auto red = attachments.colors[0], green = attachments.colors[1], depth = attachments.depth;
        graph.addPass("clear with store actions", {{red, TextureAccess::ColorAttachment},
            {green, TextureAccess::ColorAttachment}, {depth, TextureAccess::DepthAttachment}},
            [&](RenderContext*) {
                auto* target = graph.getRenderTarget(red);
                require(target, "store fixture missing attachments");
                auto& fb = target->framebuffer();
                require(fb.colorAttachments[1].storeAction == store && fb.depthStencilAttachment.storeAction == store,
                    "pool did not apply the new store actions");
                require(context.beginRendering(fb), "failed to begin store fixture");
                context.endRendering();
                return context.checkErrors("attachment store") ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
            });
        bool sampled = false;
        graph.addPass("sample green slot", {{green, TextureAccess::ShaderSample}},
            [&](RenderContext*) { sampled = true; return RenderGraphPassResult::Success; });
        beginFrame();
        require(graph.execute(&context), "invalid attachment store graph");
        endFrame();
        const bool stored = store == AttachmentStoreAction::Store;
        require(graph.wasWritten(red) && graph.wasWritten(green) == stored && graph.wasWritten(depth) == stored &&
            sampled == stored && graph.stats().failedPassCount == 0, "discarded output published or stored sibling lost");
        require(glm::length(readPixel(*graph.getTexture(red), 0, 0) - glm::vec4(2, 0, 0, 1)) < .001f,
            "discarding an attachment damaged its stored sibling");
        if (stored) require(glm::length(readPixel(*graph.getTexture(green), 0, 0) - glm::vec4(0, 3, 0, 1)) < .001f,
            "reused target lost stored color");
        if (!stored) {
            ColorAttachment conflictingView;
            conflictingView.storeAction = AttachmentStoreAction::Store;
            graph.addPass("conflicting store", {RenderGraphResourceAccess::colorAttachment(green, conflictingView)},
                [](RenderContext*) { return RenderGraphPassResult::Success; });
            require(!graph.execute(&context), "accepted a store action conflicting with the transient attachment");
        }
    }
    require(pool.stats().createCount == 1 && pool.stats().reuseCount == 1, "store action prevented allocation reuse");

    for (bool loadDepth : {false, true}) {
        desc.colors[1].loadAction = loadDepth ? AttachmentAction::Clear : AttachmentAction::Load;
        desc.depth.loadAction = loadDepth ? AttachmentAction::Load : AttachmentAction::Clear;
        RenderGraph graph(&pool);
        const auto mrt = graph.createTransientFramebuffer("reused MRT", desc);
        bool ran = false;
        graph.addPass("load reused attachment", {{mrt.colors[0], TextureAccess::ColorAttachment},
            {mrt.colors[1], TextureAccess::ColorAttachment}, {mrt.depth, TextureAccess::DepthAttachment}},
            [&](RenderContext*) { ran = true; return RenderGraphPassResult::Success; });
        beginFrame();
        const bool valid = graph.execute(&context);
        endFrame();
        require(valid && !ran && graph.stats().skippedPassCount == 1 && !graph.wasWritten(mrt.colors[0]),
            "loading an uninitialized transient attachment published stale pool contents");
    }
    require(pool.stats().createCount == 1 && pool.stats().reuseCount == 3, "load fixture did not reuse stored targets");
}

void verifyDepthReconstruction(RenderContext& context, AssetManager& assets, Renderer& renderer, Scene& scene, Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    const glm::ivec2 pixel(61, 42);
    RenderFrameOptions options;
    options.exportSceneDepth = true;
    for (const auto jitter : {glm::vec2(0), glm::vec2(.45f, -.35f)}) {
        options.jitterPixels = jitter;
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.sceneDepth && frame.sceneDepth->width() == 97 && frame.sceneDepth->height() == 61,
            "rectangular depth missing");
        const auto samples = sampleSceneDepth(context, assets, *frame.sceneDepth, pixel, beginFrame, endFrame, readPixel);
        // 亮块正对相机，首末像素以 z=0 延伸平面上的相同深度验证边界，实际取样点仍在亮块内。
        const glm::vec2 extent(97.f, 61.f);
        for (const auto probe : {pixel, glm::ivec2(0, 0), glm::ivec2(96, 60)}) {
            const auto world = frame.worldPositionFromDepth(probe, samples.foreground);
            const auto center = glm::vec2(probe) + .5f;
            // 深度像素从左下角计数，稳定相机的拾取坐标从左上角量取。
            const glm::vec2 screenPoint(center.x - jitter.x, extent.y - center.y + jitter.y);
            glm::vec3 origin, direction;
            require(frame.view.screenRay(screenPoint, extent, origin, direction), "fixture picking ray unavailable");
            const auto expected = origin - direction * (origin.z / direction.z);
            require(world && glm::length(*world - expected) < .0001f, "reconstructed position missed the plane intersection");
            const auto clip = frame.view.viewProjection() * glm::vec4(*world, 1.f);
            const auto projected = (.5f + .5f * glm::vec2(clip) / clip.w) * extent + jitter;
            require(glm::length(projected - center) < .003f, "depth and picking ray missed the source pixel center");
            std::cout << "Depth reconstruction jitter=(" << jitter.x << ',' << jitter.y << ") world=("
                      << world->x << ',' << world->y << ',' << world->z << ") error=" << glm::length(*world - expected)
                      << " pixel=(" << probe.x << ',' << probe.y << ") round-trip=" << glm::length(projected - center) << '\n';
        }
        require(!frame.worldPositionFromDepth({-1, 42}, samples.foreground) &&
            !frame.worldPositionFromDepth({97, 42}, samples.foreground) &&
            !frame.worldPositionFromDepth({61, -1}, samples.foreground) &&
            !frame.worldPositionFromDepth({61, 61}, samples.foreground), "out-of-bounds pixel produced a surface position");
        require(!frame.worldPositionFromDepth({2, 2}, samples.background) &&
            !frame.worldPositionFromDepth(pixel, -.01f) && !frame.worldPositionFromDepth(pixel, 1.01f) &&
            !frame.worldPositionFromDepth(pixel, std::numeric_limits<float>::quiet_NaN()) &&
            !RenderedFrame{}.worldPositionFromDepth(pixel, samples.foreground), "invalid depth produced a surface position");
    }
}

void verifySceneHistoryCapture(Renderer& renderer, Scene& scene, Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    RenderFrameOptions options;
    options.viewId = {23, 1};
    const auto draw = [&] {
        beginFrame();
        auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color, "missing HDR during history capture");
        return frame;
    };
    require(!draw().currentSceneHistory, "disabled capture published a history");
    options.captureSceneHistory = true;
    options.jitterPixels = {.25f, -.375f};
    const auto first = draw();
    require(first.currentSceneHistory && !first.previousSceneHistory && first.currentSceneHistory->desc().format == TextureFormat::RGBA32_Float,
        "first capture unexpectedly reused a history");
    const auto foreground = readPixel(*first.currentSceneHistory, 61, 42);
    require(std::abs(foreground.r - 8.f) < .001f && std::abs(foreground.a - 3.f) < .001f &&
        readPixel(*first.currentSceneHistory, 0, 0).a == 0.f, "wrong scene history color or positive view depth");
    // 从当前抖动画面定位右边、上边，独立按纹素距离计算稳定网格的双线性权重。
    int right = 62, above = 43;
    while (right < 68 && readPixel(*first.color, right + 1, 42).r > 4.f) ++right;
    while (above < 49 && readPixel(*first.color, 61, above).r > 4.f) ++above;
    const auto rightHistory = readPixel(*first.currentSceneHistory, right, 42);
    const auto aboveHistory = readPixel(*first.currentSceneHistory, 61, above);
    const float rightRed = rightHistory.r, aboveRed = aboveHistory.r;
    require(std::abs(rightHistory.a - 3.f) < .001f && aboveHistory.a == 0.f, "jitter blended foreground and background depth");
    require(std::abs(rightRed - 6.f) < .003f && std::abs(aboveRed - 3.f) < .003f, "history capture sampled the wrong jitter offset");
    options.jitterPixels = {};
    options.viewId.slot++;
    options.clearColor.r = 4.f;
    const auto other = draw();
    require(other.currentSceneHistory && !other.previousSceneHistory, "new viewport inherited a GPU history");
    options.viewId.slot--;
    options.bloom.enabled = true;
    options.clearColor.r = 2.f;
    const auto second = draw();
    require(second.currentSceneHistory && second.previousSceneHistory && second.currentSceneHistory != second.previousSceneHistory &&
        std::abs(readPixel(*second.previousSceneHistory, right, 42).r - rightRed) < .003f &&
        std::abs(readPixel(*second.currentSceneHistory, 0, 0).r - 2.f) < .001f &&
        std::abs(readPixel(*second.currentSceneHistory, 61, 42).r - 8.f) < .001f &&
        readPixel(*second.color, 61, 42).r > 8.1f, "GPU history mixed viewports, frame indices, or post effects");
    const auto third = draw();
    require(third.currentSceneHistory == first.currentSceneHistory && third.previousSceneHistory == second.currentSceneHistory,
        "scene history did not alternate its two targets");
    options.resetMotionHistory = true;
    const auto cut = draw();
    require(cut.currentSceneHistory && !cut.previousSceneHistory, "camera cut retained a GPU history");
    options.resetMotionHistory = false;
    options.captureSceneHistory = false;
    require(!draw().currentSceneHistory, "capture did not turn off");
    options.captureSceneHistory = true;
    require(!draw().previousSceneHistory, "capture reused history across a gap");
    options.sceneSamples = 4;
    const auto multi = draw();
    require((multi.currentSceneHistory != nullptr) == (multi.sceneSamples == 1), "capture disagrees with actual sample count");
    renderer.releaseViewHistory(options.viewId);
    options.viewId.slot++;
    renderer.releaseViewHistory(options.viewId);
    std::cout << "Stable scene history right/above HDR=" << rightRed << '/' << aboveRed << " view depth=" << foreground.a << '\n';
}

void verifyReprojectedHistory(RenderContext& context, AssetManager& assets, Renderer& renderer, Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    Scene scene("History reprojection");
    require(addViewerBloomSample(scene, assets), "missing moving reprojection surface");
    auto* mover = scene.getRootChildren().back().get();
    require(addViewerBloomSample(scene, assets), "missing reprojection border surface");
    const float pixelSize = 6.f * std::tan(glm::radians(22.5f)) / 61.f;
    scene.getRootChildren().back()->getTransform().setLocalPosition({-61 * pixelSize, 0, 0});
    RenderFrameOptions options;
    options.exportReprojectedHistory = true;
    options.jitterPixels = {.25f, -.375f};
    const auto draw = [&] {
        beginFrame();
        auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.currentSceneHistory && frame.sceneVelocity && frame.sceneVelocityValidity, "missing reprojection inputs");
        return frame;
    };
    const auto first = draw();
    require(!first.reprojectedSceneHistory, "first frame published a reprojected image");
    mover->getTransform().setLocalPosition({12 * pixelSize, -6 * pixelSize, 0});
    auto material = std::make_shared<MaterialAsset>(*mover->getMeshes().front()->effectiveMaterialAsset());
    material->material.emissiveColor.r = 2.f;
    mover->getMeshes().front()->publishSourceMaterial(material);
    options.jitterPixels = {-.375f, .25f};
    const auto moved = draw();
    require(moved.reprojectedSceneHistory && moved.previousSceneHistory, "moving surface lost its reprojection");
    const auto atMover = readPixel(*moved.reprojectedSceneHistory, 73, 36);
    // 左侧亮块静止，右边缘已在前图稳定网格中重建为 6。速度严格为零，两帧不同的光栅抖动不能再次加到前图 UV。
    const auto edge = readPixel(*moved.reprojectedSceneHistory, 3, 42);
    std::cout << "Reprojected stationary edge red/depth=" << edge.r << '/' << edge.a << '\n';
    require(std::abs(edge.r - 6.f) < .003f && std::abs(edge.a - 3.f) < .001f, "history reprojection applied jitter twice");
    require(std::abs(atMover.r - 8.f) < .003f && std::abs(atMover.a - 3.f) < .001f &&
        readPixel(*moved.previousSceneHistory, 73, 36).a == 0 && std::abs(readPixel(*moved.currentSceneHistory, 73, 36).r - 2.f) < .003f &&
        readPixel(*moved.reprojectedSceneHistory, 61, 42) == glm::vec4(0), "reprojection selected current color, wrong direction or background");
    mover->markMotionDiscontinuity();
    const auto cut = draw();
    require(cut.reprojectedSceneHistory && readPixel(*cut.reprojectedSceneHistory, 73, 36) == glm::vec4(0),
        "invalid instance velocity sampled history");
    // 将上一帧物体移出左边界；边界内另有静止亮块，错误地钳制 UV 会从该亮块取色。
    mover->getTransform().setLocalPosition({-80 * pixelSize, 0, 0});
    draw();
    mover->getTransform().setLocalPosition({0, 0, 0});
    const auto entered = draw();
    require(entered.previousSceneHistory && entered.reprojectedSceneHistory && readPixel(*entered.previousSceneHistory, 0, 42).a > 0 &&
        readPixel(*entered.sceneVelocityValidity, 61, 42).r == 1 && readPixel(*entered.reprojectedSceneHistory, 61, 42) == glm::vec4(0),
        "out-of-bounds reprojection sampled the clamped border");
    std::cout << "Reprojected moving surface prior/current red=" << atMover.r << "/2 prior depth=" << atMover.a << '\n';

    // 前图第 64 列是亮块，65 列是背景。当前点更近，调整平移让它回查约第 64.375 列。
    options.jitterPixels = {};
    options.resetMotionHistory = true;
    material->material.emissiveColor.r = 8.f;
    draw();
    options.resetMotionHistory = false;
    const glm::ivec2 probe(28, 42);
    const float currentDepth = 2.5f, previousDepth = 3.f;
    const glm::vec2 centerIndex(48, 30), previousIndex(64.375f, 42.f);
    const glm::vec2 shift = pixelSize * ((glm::vec2(probe) - centerIndex) * (currentDepth / previousDepth) -
        (previousIndex - centerIndex));
    mover->getTransform().setLocalPosition({shift.x, shift.y, previousDepth - currentDepth});
    material->material.emissiveColor.r = 2.f;
    const auto fractional = draw();
    require(fractional.reprojectedSceneHistory && fractional.previousSceneHistory, "missing fractional reprojection");
    const auto motion = sampleFrameTexture(context, assets, *fractional.sceneVelocity, probe, beginFrame, endFrame, readPixel);
    const glm::vec2 priorPixel = glm::vec2(probe) - glm::vec2(motion.foreground) * glm::vec2(97, 61);
    require(glm::length(priorPixel - previousIndex) < .04f, "unexpected RG16F displacement at fractional probe");
    const auto left = readPixel(*fractional.previousSceneHistory, 64, 42);
    const auto right = readPixel(*fractional.previousSceneHistory, 65, 42);
    const auto current = readPixel(*fractional.currentSceneHistory, probe.x, probe.y);
    const auto sampled = readPixel(*fractional.reprojectedSceneHistory, probe.x, probe.y);
    const float expected = glm::mix(left.r, right.r, priorPixel.x - 64.f);
    require(std::abs(left.r - 8.f) < .001f && std::abs(left.a - previousDepth) < .001f && right == glm::vec4(0) &&
        std::abs(current.a - currentDepth) < .001f, "fractional history fixture has no color or depth discontinuity");
    // 允许滤波权重在 1/16 纹素内量化；最近邻会返回 8，与期望约 5 的差值远超该误差。
    require(std::abs(sampled.r - expected) <= std::abs(left.r - right.r) / 16.f + .001f &&
        std::abs(sampled.a - left.a) < .001f, "fractional reprojection must filter prior RGB and fetch nearest prior depth");
    std::cout << "Fractional reprojection prior x=" << priorPixel.x << " red/expected=" << sampled.r << '/' << expected
              << " prior/current depth=" << sampled.a << '/' << current.a << '\n';
}

void verifyForegroundMotion(RenderContext& context, AssetManager& assets, Renderer& renderer, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    Scene scene("Nearest motion");
    Camera camera({0, 0, 3});
    require(addViewerBloomSample(scene, assets) && addViewerBloomSample(scene, assets), "missing foreground motion surfaces");
    auto* front = scene.getRootChildren().back().get();
    RenderFrameOptions options;
    options.captureSceneHistory = true;
    options.exportForegroundMotion = true;
    options.exportReprojectedHistory = true;
    const auto draw = [&] {
        beginFrame();
        auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.currentSceneHistory && frame.foregroundMotion && frame.sceneVelocity, "missing nearest foreground motion");
        return frame;
    };
    front->getTransform().setLocalPosition({-.35f, -.08f, .25f});
    draw();
    front->getTransform().setLocalPosition({-.21f, -.08f, .5f});
    const auto moved = draw();
    // 后表面静止，左下邻居属于沿 X/Z 移动的前表面。等深邻居按扫描顺序取左下。
    require(moved.reprojectedSceneHistory && !moved.depthValidatedSceneHistory &&
        readPixel(*moved.reprojectedSceneHistory, 64, 42).a > 0.f,
        "foreground motion and raw reprojection implicitly enabled depth validation");
    const glm::ivec2 edge(62, 42), nearPixel(61, 41);
    const auto raw = [&](glm::ivec2 p) {
        return glm::vec2(sampleFrameTexture(context, assets, *moved.sceneVelocity, p, beginFrame, endFrame, readPixel).foreground);
    };
    const auto nearVelocity = raw(nearPixel);
    const auto selected = readPixel(*moved.foregroundMotion, edge.x, edge.y);
    require(std::abs(readPixel(*moved.currentSceneHistory, edge.x, edge.y).a - 3.f) < .001f &&
        raw(edge) == glm::vec2(0) && nearVelocity.x > .02f, "motion fixture does not straddle moving and stationary surfaces");
    require(glm::length(glm::vec2(selected) - nearVelocity) < .0001f &&
        std::abs(selected.z - 2.75f) < .001f && std::abs(selected.w - 2.5f) < .001f &&
        readPixel(*moved.foregroundMotion, 0, 0) == glm::vec4(0), "nearest motion and depth did not come from the same foreground");
    front->markMotionDiscontinuity();
    options.exportDepthValidatedHistory = true;
    const auto invalid = draw();
    require(invalid.depthValidatedSceneHistory && readPixel(*invalid.depthValidatedSceneHistory, 64, 42).a > 0.f,
        "explicit depth validation did not run alongside foreground motion");
    const auto discontinuous = readPixel(*invalid.foregroundMotion, edge.x, edge.y);
    require(glm::vec3(discontinuous) == glm::vec3(0) && std::abs(discontinuous.w - 2.5f) < .001f,
        "invalid foreground inherited valid motion from behind it");
    std::cout << "Foreground motion UV=" << selected.x << ',' << selected.y << " prior/current Z=" << selected.z << '/' << selected.w << '\n';
}

void verifyHistoryDepthTest(AssetManager& assets, Renderer& renderer, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    Scene scene("History occlusion");
    Camera camera({0, 0, 3});
    require(addViewerBloomSample(scene, assets), "missing rear history surface");
    auto* rear = scene.getRootChildren().back().get();
    require(addViewerBloomSample(scene, assets), "missing front history surface");
    auto* front = scene.getRootChildren().back().get();
    front->getTransform().setLocalPosition({-.08f, -.08f, .5f});
    front->getMeshes().front()->effectiveMaterialAsset()->material.emissiveColor.r = 4.f;
    RenderFrameOptions options;
    options.exportDepthValidatedHistory = true;
    options.jitterPixels = {.25f, -.25f};
    const auto draw = [&] {
        beginFrame();
        auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && frame.currentSceneHistory && frame.sceneVelocityValidity &&
            frame.sceneVelocityValidity->desc().format == TextureFormat::RGBA8_UNorm, "missing depth-capable velocity");
        return frame;
    };
    const auto seed = draw();
    require(!seed.depthValidatedSceneHistory, "depth-tested history appeared on first frame");
    front->getTransform().setLocalPosition({2, 0, .5f});
    const auto exposed = draw();
    const auto atCenter = [&](const Texture2D* texture) {
        require(texture, "missing history depth test texture");
        return readPixel(*texture, 62, 43);
    };
    const auto wrongSurface = atCenter(exposed.reprojectedSceneHistory);
    require(std::abs(wrongSurface.r - 4.f) < .001f && std::abs(wrongSurface.a - 2.5f) < .001f &&
        std::abs(atCenter(exposed.currentSceneHistory).a - 3.f) < .001f && atCenter(exposed.depthValidatedSceneHistory) == glm::vec4(0),
        "previous occluder was accepted on a newly exposed surface");
    camera.setPosition({0, 0, 2.75f});
    const auto cameraMoved = draw();
    const auto keptCamera = atCenter(cameraMoved.depthValidatedSceneHistory);
    require(std::abs(keptCamera.r - 8.f) < .001f && std::abs(keptCamera.a - 3.f) < .001f &&
        std::abs(atCenter(cameraMoved.currentSceneHistory).a - 2.75f) < .001f, "camera translation rejected the same surface");
    // 调整横向平移，让向相机移动的亮块继续覆盖同一探针。
    rear->getTransform().setLocalPosition({-.05f, -.04f, .25f});
    const auto objectMoved = draw();
    const auto keptObject = atCenter(objectMoved.depthValidatedSceneHistory);
    require(std::abs(keptObject.r - 8.f) < .001f && std::abs(keptObject.a - 2.75f) < .001f &&
        std::abs(atCenter(objectMoved.currentSceneHistory).a - 2.5f) < .001f, "object translation rejected the same surface");
    std::cout << "History depth test rejected occluder=" << wrongSurface.a << " kept camera/object prior depths="
              << keptCamera.a << '/' << keptObject.a << '\n';
    camera.setPosition({0, 0, 3});
    rear->getTransform().setLocalPosition({0, 0, 0});
    for (const float separation : {.035f, .045f}) {
        options.resetMotionHistory = true;
        front->getTransform().setLocalPosition({0, 0, separation});
        draw();
        options.resetMotionHistory = false;
        front->getTransform().setLocalPosition({2, 0, separation});
        const auto tested = draw();
        const auto raw = atCenter(tested.reprojectedSceneHistory);
        const auto accepted = atCenter(tested.depthValidatedSceneHistory);
        // 后表面前深度为 3，阈值为 0.01 + 0.01 × 3 = 0.04 世界单位。
        require(std::abs(raw.a - (3.f - separation)) < .001f &&
            (separation < .04f ? accepted == raw : accepted == glm::vec4(0)), "absolute plus relative depth tolerance changed");
    }
    // 保持同一探针落在亮块中。前深度改为 6 后阈值为 0.07，刚才被拒的 0.045 间距应通过。
    camera.setPosition({-.53f, -.47f, 6});
    options.resetMotionHistory = true;
    front->getTransform().setLocalPosition({0, 0, .045f});
    draw();
    options.resetMotionHistory = false;
    front->getTransform().setLocalPosition({2, 0, .045f});
    const auto farther = draw();
    require(std::abs(atCenter(farther.depthValidatedSceneHistory).a - 5.955f) < .001f, "relative depth tolerance did not grow with distance");
    camera.setPosition({0, 0, 3.14159f});
    draw();
    const auto encoded = atCenter(draw().sceneVelocityValidity);
    // 3.14159f 的 IEEE 754 位串为 0x40490FD0，舍弃最低字节后可直接核对 G、B、A 的次序。
    require(glm::ivec4(glm::round(encoded * 255.f)) == glm::ivec4(255, 0x40, 0x49, 0x0F), "previous depth bytes changed order or precision");
}

void verifyHistoryColorClip(AssetManager& assets, Renderer& renderer, Camera& camera, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    Scene scene("Temporal color clipping");
    require(addViewerBloomSample(scene, assets), "missing color clip geometry");
    auto& material = scene.getRootChildren().front()->getMeshes().front()->effectiveMaterialAsset()->material;
    material.emissiveColor = glm::vec3(0);
    RenderFrameOptions options;
    options.exportColorClippedHistory = true;
    options.clearColor = {4, 0, 0, 1};
    const auto draw = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && frame.currentSceneHistory, "missing clipping inputs");
        return frame;
    };
    require(!draw().colorClippedSceneHistory, "first frame published clipped history");
    material.emissiveColor = {0, 4, 0};
    const auto changed = draw();
    require(changed.depthValidatedSceneHistory && changed.colorClippedSceneHistory, "missing clipped history");
    const auto validated = readPixel(*changed.depthValidatedSceneHistory, 64, 42);
    const auto edge = readPixel(*changed.colorClippedSceneHistory, 64, 42);
    const auto middle = readPixel(*changed.colorClippedSceneHistory, 61, 42);
    // 绿前景 Y=2，红背景 Y=1，历史黑色 Y=0。沿绿到黑的线段，边缘邻域容许走一半，内部邻域容许零步。
    require(glm::vec3(validated) == glm::vec3(0) && std::abs(validated.a - 3.f) < .001f &&
        glm::length(edge - glm::vec4(0, 2, 0, validated.a)) < .001f &&
        glm::length(middle - glm::vec4(0, 4, 0, validated.a)) < .001f &&
        readPixel(*changed.colorClippedSceneHistory, 65, 42) == glm::vec4(0), "history escaped its current YCoCg neighborhood");
    const auto stable = draw();
    require(stable.colorClippedSceneHistory && readPixel(*stable.colorClippedSceneHistory, 64, 42) ==
        readPixel(*stable.depthValidatedSceneHistory, 64, 42), "in-range history was modified");
    // 保持同一红绿邻域。第一组受 Co 上限 2 约束，第二组受 Cg 下限 -1 约束，三个 RGB 通道共用线段比例。
    struct ChromaCase { glm::vec3 history; float fraction; };
    for (const auto& test : {ChromaCase{{6, 1, 0}, 2.f / 3.f}, ChromaCase{{3, 0, 3}, 6.f / 7.f}}) {
        material.emissiveColor = test.history;
        draw();
        material.emissiveColor = {0, 4, 0};
        const auto clipped = draw();
        require(clipped.colorClippedSceneHistory && glm::length(glm::vec3(readPixel(*clipped.colorClippedSceneHistory, 64, 42)) -
            glm::mix(material.emissiveColor, test.history, test.fraction)) < .001f, "chroma did not limit the history segment");
    }
    std::cout << "YCoCg clip green interior/edge=" << middle.g << '/' << edge.g << " validated depth=" << edge.a << '\n';
    material.emissiveColor = glm::vec3(.001f);
    draw();
    material.emissiveColor = glm::vec3(65504.f);
    require(addViewerBloomSample(scene, assets), "missing diagonal neighbor");
    auto* corner = scene.getRootChildren().back().get();
    corner->getMeshes().front()->effectiveMaterialAsset()->material.emissiveColor = glm::vec3(0);
    // 把更靠近相机的小方片放在 (62,43) 纹素中心，与 (61,42) 仅对角相邻。
    const float unitsPerPixel = 2.f * 2.9f * std::tan(glm::radians(22.5f)) / 61.f;
    corner->getTransform().setLocalScale({.1f, .1f, 1.f});
    corner->getTransform().setLocalPosition({14 * unitsPerPixel - .053f, 13 * unitsPerPixel - .047f, .1f});
    const auto contrast = draw();
    for (int y = 41; y <= 43; ++y) for (int x = 60; x <= 62; ++x) {
        const auto rgb = glm::vec3(readPixel(*contrast.currentSceneHistory, x, y));
        require(rgb == glm::vec3(x == 62 && y == 43 ? 0.f : 65504.f), "incorrect diagonal-only color clip fixture");
    }
    require(contrast.depthValidatedSceneHistory && contrast.colorClippedSceneHistory, "missing high-contrast clip output");
    const auto dark = readPixel(*contrast.depthValidatedSceneHistory, 61, 42);
    const auto retained = readPixel(*contrast.colorClippedSceneHistory, 61, 42);
    std::cout << "In-box HDR gray prior/clipped=" << dark.r << '/' << retained.r << '\n';
    require(std::abs(dark.r - .001f) < 1e-6f && retained == dark, "color clip lost an in-box HDR history across a high-contrast diagonal");
}

void verifyNativeMaskAlignment(RenderContext& context, AssetManager& assets, Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    const int savedWidth = context.windowsWidth, savedHeight = context.windowsHeight;
    Renderer taa(context, assets), reference(context, assets);
    taa.resize(3, 3);
    reference.resize(3, 3);
    Scene scene("Asymmetric emissive mask");
    require(addViewerBloomSample(scene, assets), "missing alignment geometry");
    auto& transform = scene.getRootChildren().front()->getTransform();
    transform.setLocalScale({3.f, 2.7f, 1.f});
    transform.setLocalPosition({-1.59f, -2.1f, 0});
    const auto draw = [&](Renderer& renderer, const RenderFrameOptions& options) {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color, "missing alignment frame");
        return frame;
    };
    RenderFrameOptions options;
    options.upscaler = UpscalerMode::NativeTaa;
    options.bloom.enabled = true;
    options.bloom.intensity = 1.f;
    for (int phase = 0; phase < 2; ++phase) {
        const auto f = draw(taa, options);
        require(f.nativeTaaApplied, "missing aligned TAA base");
        const float halo = readPixel(*f.color, 0, 2).r - readPixel(*f.temporalResolvedHistory, 0, 2).r;
        // 夹具只有一个底行中心的发光纹素。3×3 只产生一层 1×1 Bloom，四个轴向采样中仅底边有贡献。
        RenderFrameOptions raster;
        raster.jitterPixels = f.jitterPixels;
        const auto raw = draw(reference, raster);
        for (int y = 0; y < 3; ++y) for (int x = 0; x < 3; ++x)
            require(std::abs(readPixel(*raw.color, x, y).r - (x == 1 && y == 0 ? 8.f : 0.f)) < .001f, "asymmetric mask changed coverage");
        const float expected = 2.f * (1.f - std::abs(f.jitterPixels.x));
        require(std::abs(halo - expected) < .01f && std::abs(halo - 2.f) > .05f,
            "emissive Bloom mask did not track the stable TAA base");
        std::cout << "Native mask phase=" << phase << " halo/reference=" << halo << '/' << expected << '\n';
    }
    context.windowsWidth = savedWidth;
    context.windowsHeight = savedHeight;
}

void verifyNativeEdgeMotion(RenderContext& context, AssetManager& assets, Renderer& renderer, Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    Scene scene("Paired native motion");
    const auto addSurface = [&](float gray) {
        require(addViewerBloomSample(scene, assets), "missing temporal edge surface");
        auto* node = scene.getRootChildren().back().get();
        node->getMeshes().front()->effectiveMaterialAsset()->material.emissiveColor = glm::vec3(gray);
        return node;
    };
    // 在 97×61 稳定网格指定四边。改变 Z 时也调整模型比例，保持投影大小，便于独立预测八像素平移。
    const auto place = [](SceneNode& node, float z, float left, float right, float bottom, float top) {
        const float scale = 2.f * z * std::tan(glm::radians(22.5f)) / 61.f;
        const glm::vec2 stretch = glm::vec2(right - left, top - bottom) * scale / glm::vec2(.30f, .34f);
        node.getTransform().setLocalScale({stretch.x, stretch.y, 1.f});
        node.getTransform().setLocalPosition({(left - 48.5f) * scale - .38f * stretch.x,
            (bottom - 30.5f) * scale - .30f * stretch.y, 3.f - z});
    };
    auto* rear = addSurface(1.f);
    auto* donor = addSurface(5.f);
    auto* front = addSurface(5.f);
    place(*rear, 3.f, 30, 80, 20, 55);
    place(*donor, 2.51f, 38, 59, 35, 50);
    place(*front, 2.5f, 48, 54, 37, 47);
    RenderFrameOptions options;
    options.upscaler = UpscalerMode::NativeTaa;
    options.exportColorClippedHistory = true;
    const auto draw = [&] {
        beginFrame();
        auto f = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(f.nativeTaaApplied && f.temporalFeedback, "missing native edge history");
        return f;
    };
    const auto feedback = [&](const RenderedFrame& f, int x) {
        return glm::vec2(sampleFrameTexture(context, assets, *f.temporalFeedback, {x,42}, beginFrame, endFrame, readPixel).foreground);
    };
    for (int i = 0; i < 7; ++i) draw();
    rear->markMotionDiscontinuity();
    const auto before = draw();
    require(feedback(before, 54).g == 8.f && feedback(before, 62).g == 1.f &&
        std::abs(readPixel(*before.temporalResolvedHistory, 54, 42).r - 5.f) < .001f &&
        std::abs(readPixel(*before.temporalResolvedHistory, 62, 42).r - 1.f) < .001f, "prior motion candidates are not distinguishable");
    place(*donor, 2.51f, 0, 21, 35, 50);
    place(*front, 2.99f, 56, 62, 37, 47);
    options.display.enabled = true;
    options.temporalDebug = TemporalDebugView::Velocity;
    const auto moved = draw();
    const auto at = [&](const Texture2D* t) { require(t, "missing native motion stage"); return readPixel(*t, 62, 42); };
    const auto motion = at(moved.foregroundMotion);
    require(glm::length(glm::vec3(at(moved.displayColor)) - glm::vec3(1,.5,.5)) < .002f, "velocity view did not show the selected eight-pixel motion");
    const auto state = feedback(moved, 62);
    const auto centerMotion = sampleFrameTexture(context, assets, *moved.sceneVelocity, {62,42}, beginFrame, endFrame, readPixel);
    require(glm::length(glm::vec2(centerMotion.foreground)) < .0001f && std::abs(motion.r * 97.f - 8.f) < .02f &&
        std::abs(motion.b - 2.5f) < .001f && std::abs(motion.a - 2.99f) < .001f, "wrong motion or depth at native edge");
    const auto past = at(moved.reprojectedSceneHistory);
    require(std::abs(past.r - 5.f) < .001f && std::abs(past.a - 2.51f) < .001f && at(moved.depthValidatedSceneHistory) == past,
        "native reprojection or depth test used the stationary center");
    const float current = at(moved.currentSceneHistory).r, clipped = at(moved.colorClippedSceneHistory).r;
    const float relative = std::max(std::abs(current - clipped) / std::max(current, clipped),
        std::abs(current - past.r) / std::max(current, past.r));
    const float weight = .875f / (2.f + relative);
    require(state.g == 8.f && std::abs(state.r - weight) < .001f &&
        std::abs(at(moved.color).r - glm::mix(current, clipped, weight)) < .003f, "native feedback used the center sample count or speed");
    place(*front, 2.5f, 56, 62, 37, 47);
    options.temporalDebug = TemporalDebugView::Rejection;
    const auto separated = draw();
    require(feedback(separated, 62) == glm::vec2(0,1) && at(separated.depthValidatedSceneHistory) == glm::vec4(0),
        "separate foreground layer leaked into the rear surface");
    require(glm::vec3(at(separated.displayColor)) == glm::vec3(1,.5,0), "debug view did not identify the separated foreground layer");
    std::cout << "Native moving edge prior=" << past.r << " age/weight=" << state.g << '/' << state.r << '\n';
}

void verifyTemporalReactivity(RenderContext& context, AssetManager& assets, Renderer& renderer, Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel, float scale = 1.f) {
    Scene scene("Temporal reactivity");
    require(addViewerBloomSample(scene, assets), "missing reactive base");
    auto* base = scene.getRootChildren().front().get();
    auto& gray = base->getMeshes().front()->effectiveMaterialAsset()->material.emissiveColor;
    gray = glm::vec3(1.f);
    base->getTransform().setLocalScale({6.f, 3.f, 1.f});
    base->getTransform().setLocalPosition({-2.7f, -1.f, 0.f});
    RenderFrameOptions options;
    options.renderScale = scale;
    options.upscaler = scale < 1.f ? UpscalerMode::Taau : UpscalerMode::NativeTaa;
    options.exportColorClippedHistory = true;
    options.viewId = {48, 1};
    const auto draw = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.appliedUpscaler == options.upscaler && frame.temporalFeedback, "missing reactive output");
        return frame;
    };
    const auto weight = [&](const RenderedFrame& frame, int x) {
        return sampleFrameTexture(context, assets, *frame.temporalFeedback, {x,42}, beginFrame, endFrame, readPixel).foreground.r;
    };
    for (int i = 0; i < 8; ++i) draw();
    require(weight(draw(), 61) == .875f, "opaque reference lost history");
    require(addViewerBloomSample(scene, assets), "missing transparent surface");
    auto* glass = scene.getRootChildren().back().get();
    auto& material = glass->getMeshes().front()->effectiveMaterialAsset()->material;
    material.alphaMode = MaterialAlphaMode::Blend;
    material.opacity = .5f;
    material.emissiveColor = glm::vec3(1.f);
    glass->getTransform().setLocalPosition({0,0,.1f});
    const auto covered = draw();
    const float inside = weight(covered, 61), outside = weight(covered, 47);
    require(inside == .125f && outside == .875f, "transparent coverage was not localized");
    glass->getTransform().setLocalPosition({20,0,.1f});
    const float vacated = weight(draw(), 61);
    require(vacated == .125f && weight(draw(), 61) == .875f, "vacated transparent bounds were not limited for one frame");
    gray = glm::vec3(9.f);
    const auto flash = draw();
    const float flashWeight = weight(flash, 61);
    require(std::abs(flashWeight - .875f / (1.f + 8.f/9.f)) < .001f &&
        std::abs(readPixel(*flash.temporalResolvedHistory, 61,42).r - 9.f) < .001f,
        "color clipping hid the highlight change from the feedback weight");
    std::cout << "Native reactive weight covered/outside/vacated/flash=" << inside << '/' << outside << '/' << vacated << '/' << flashWeight << '\n';
    material.emissiveColor = gray;
    glass->getTransform().setLocalPosition({0,0,.1f});
    draw();
    glass->getTransform().setLocalPosition({20,0,.1f});
    // 底面水平移动八个像素。当前 69、55 都在旧玻璃之外，回查的 61 在玻璃内，47 在外。
    const float unitsPerPixel = 6.f * std::tan(glm::radians(22.5f)) / 61.f;
    base->getTransform().setLocalPosition({-2.7f + 8.f * unitsPerPixel, -1.f, 0.f});
    const auto moved = draw();
    const auto sceneProbe = glm::ivec2((glm::vec2(69.5f, 42.5f) / glm::vec2(moved.displayExtent)) *
        glm::vec2(moved.sceneExtent) + moved.jitterPixels);
    require(moved.depthValidatedSceneHistory && moved.foregroundMotion &&
        std::abs(readPixel(*moved.foregroundMotion, sceneProbe.x, sceneProbe.y).r * 97.f - 8.f) < .02f &&
        readPixel(*moved.depthValidatedSceneHistory, 69,42).a > 0.f, "missing validated eight-pixel reactive motion");
    const float movingInside = weight(moved, 69), movingOutside = weight(moved, 55);
    const float expectedWeight = .875f / (1.f + static_cast<float>(moved.sceneExtent.x) / moved.displayExtent.x);
    require(movingInside == .125f && std::abs(movingOutside - expectedWeight) < .001f,
        "transparent history bounds did not follow the reprojected sample");
    std::cout << upscalerModeText(moved.appliedUpscaler) << " moving reactive inside/outside=" << movingInside << '/' << movingOutside << '\n';
    renderer.releaseViewHistory(options.viewId);
}

void writeSequenceFrame(const std::filesystem::path& directory, int tick, const Texture2D& history, const ReadPixel& readPixel) {
    if (directory.empty()) return;
    std::ofstream image(directory / (std::to_string(tick) + ".pgm"), std::ios::binary);
    image << "P5\n" << history.width() << ' ' << history.height() << "\n255\n";
    for (int y = static_cast<int>(history.height()) - 1; y >= 0; --y) {
        for (unsigned x = 0; x < history.width(); ++x) {
            const float gray = std::max(0.f, readPixel(history, x, y).r);
            image.put(static_cast<char>(std::lround(255.f * std::pow(gray / (1.f + gray), 1.f/2.2f))));
        }
    }
    image.close();
    require(static_cast<bool>(image), "could not write temporal sequence frame");
}

class ShutterCaptureWriter {
public:
    explicit ShutterCaptureWriter(const std::filesystem::path& directory) : directory_(directory) {
        std::filesystem::create_directories(directory_);
        require(std::filesystem::is_empty(directory_), "shutter capture directory must be empty");
        measurements_.open(directory_ / "measurements.csv");
        require(static_cast<bool>(measurements_), "could not create shutter capture measurements");
        measurements_ << "case,x,y,valid,vx_px_per_frame,vy_px_per_frame,axis_degrees,"
                         "frame_seconds,shutter_seconds,radius_limit_px,exposure_width_px\n";
    }

    void write(const char* name, RenderContext& context, const RenderedFrame& frame, glm::ivec2 probe,
        float frameSeconds, const ShutterBlurOptions& options) {
        require(frame.sceneVelocity && frame.sceneVelocityValidity && frame.color, "missing shutter capture attachments");
        const glm::ivec2 size(frame.sceneVelocity->width(), frame.sceneVelocity->height());
        const auto extentOf = [](const Texture2D& texture) { return glm::ivec2(texture.width(), texture.height()); };
        require(extentOf(*frame.color) == size && extentOf(*frame.sceneVelocityValidity) == size,
            "shutter capture attachments have differing sizes");
        require(probe.x >= 0 && probe.y >= 0 && probe.x < size.x && probe.y < size.y,
            "shutter capture probe is outside the attachment");
        const auto count = std::size_t(size.x) * size.y;
        std::vector<glm::vec2> velocity(count);
        std::vector<glm::vec4> validity(count), hdr(count);
        context.bindTexture2D(0, frame.sceneVelocity);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RG, GL_FLOAT, velocity.data());
        context.bindTexture2D(0, frame.sceneVelocityValidity);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, validity.data());
        context.bindTexture2D(0, frame.color);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, hdr.data());
        require(glGetError() == GL_NO_ERROR, "OpenGL shutter attachment capture failed");

        writePpm(std::string(name) + "-velocity.ppm", size, [&](std::size_t i) {
            if (validity[i].r < .5f) return glm::vec3(0.f);
            const glm::vec2 pixels = velocity[i] * glm::vec2(size);
            // RG 表示有符号的 XY 速度，亮度 B 表示速度大小，统一按 32 px/帧显示。
            return glm::vec3(.5f + .5f * pixels / 32.f, glm::length(pixels) / 32.f);
        });
        writePpm(std::string(name) + "-preview.ppm", size, [&](std::size_t i) {
            // 预览应用固定曝光和显示编码，原速度向量另写入 CSV。
            const auto linear = glm::vec3(1.f) - glm::exp(-glm::max(glm::vec3(hdr[i]), glm::vec3(0.f)));
            return glm::pow(linear, glm::vec3(1.f / 2.2f));
        });

        const auto index = std::size_t(probe.y) * size.x + probe.x;
        const bool valid = validity[index].r >= .5f;
        const glm::vec2 pixels = valid ? velocity[index] * glm::vec2(size) : glm::vec2(0.f);
        const float exposureWidth = valid && frameSeconds > 0.f
            ? (std::min)(2.f * options.maxRadiusPx, glm::length(pixels) * options.shutterSeconds / frameSeconds) : 0.f;
        const float angle = valid ? glm::degrees(std::atan2(pixels.y, pixels.x)) : 0.f;
        measurements_ << name << ',' << probe.x << ',' << probe.y << ',' << valid << ',' << pixels.x << ',' << pixels.y
                      << ',' << angle << ',' << frameSeconds << ',' << options.shutterSeconds << ','
                      << options.maxRadiusPx << ',' << exposureWidth << '\n';
        require(static_cast<bool>(measurements_), "could not write shutter capture measurements");
    }

private:
    template<class ColorAt>
    void writePpm(const std::string& name, glm::ivec2 size, ColorAt colorAt) {
        std::ofstream output(directory_ / name, std::ios::binary);
        output << "P6\n" << size.x << ' ' << size.y << "\n255\n";
        for (int y = size.y - 1; y >= 0; --y) {
            for (int x = 0; x < size.x; ++x) {
                const auto color = glm::clamp(colorAt(std::size_t(y) * size.x + x), glm::vec3(0.f), glm::vec3(1.f));
                const unsigned char pixel[]{static_cast<unsigned char>(std::lround(255.f * color.r)),
                    static_cast<unsigned char>(std::lround(255.f * color.g)),
                    static_cast<unsigned char>(std::lround(255.f * color.b))};
                output.write(reinterpret_cast<const char*>(pixel), sizeof(pixel));
            }
        }
        output.close();
        require(static_cast<bool>(output), "could not write shutter capture image");
    }

    std::filesystem::path directory_;
    std::ofstream measurements_;
};

void verifyShutterBlur(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixel& readPixel, ShutterCaptureWriter* frames = nullptr) {
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    Scene scene("Shutter blur");
    ViewerTemporalDemo demo;
    require(demo.initialize(scene, assets), "missing shutter test scene");
    Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.effect = PostProcessEffect::ShutterBlur;
    options.exportSceneVelocity = frames != nullptr;
    options.bloom.enabled = false;
    options.shutterBlur.shutterSeconds = 1.f / 60.f;
    options.shutterBlur.samples = 13;
    const auto render = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color, "missing shutter HDR frame");
        return frame;
    };
    constexpr int row = 45;
    constexpr std::array probes{51, 53, 55};
    constexpr int first = probes.front() - 6, last = probes.back() + 6;
    const auto isShutter = [](const RenderedFrame& frame) {
        return frame.color->desc().debugName.find("post.shutter") == 0;
    };
    const float worldUnitsPerPixel = 3.f * std::tan(glm::radians(22.5f)) / 30.5f;
    const auto source = render();
    require(!isShutter(source), "first frame ran shutter without a previous sample");
    std::array<float, last - first + 1> red{};
    for (int x = first; x <= last; ++x) red[x - first] = readPixel(*source.color, x, row).r;
    const auto expected = [&](int x, int radius) {
        float sum = 0.f;
        for (int offset = -radius; offset <= radius; ++offset) sum += red[x + offset - first];
        return sum / float(2 * radius + 1);
    };
    const auto verify = [&](float frequency, float cap, int radius) {
        options.shutterBlur.maxRadiusPx = cap;
        options.resetMotionHistory = true;
        options.time = 0;
        // 相机平移后回到同一位置；3 单位远的墙面在曝光期间总共移动 12 px。
        camera.setPosition({720.f * worldUnitsPerPixel / frequency, 0, 3});
        const auto cut = render();
        require(!isShutter(cut), "cut borrowed shutter motion from another shot");
        if (frames && frequency == 60.f && cap == 24.f)
            frames->write("cut", context, cut, {48, row}, 0.f, options.shutterBlur);
        options.resetMotionHistory = false;
        options.time = 1.f / frequency;
        camera.setPosition({0, 0, 3});
        const auto moved = render();
        require(isShutter(moved) && moved.sceneVelocity, "shutter did not consume valid scene velocity");
        float changed = 0.f;
        float maxError = 0.f;
        int errorX = probes.front();
        for (int x : probes) {
            const auto actual = readPixel(*moved.color, x, row).r;
            changed = (std::max)(changed, std::abs(actual - red[x - first]));
            const float error = std::abs(actual - expected(x, radius));
            if (error > maxError) {
                maxError = error;
                errorX = x;
            }
        }

        const auto velocity = sampleFrameTexture(context, assets, *moved.sceneVelocity, {48, row}, beginFrame, endFrame, readPixel);

        std::cout << "Shutter " << frequency << " Hz: velocity=" << velocity.foreground.x * 97.f
                  << " px/frame, radius=" << radius << " px, largest red change=" << changed
                  << ", max error=" << maxError << " at x=" << errorX << '\n';
        require(std::abs(velocity.foreground.x * 97.f - 720.f / frequency) < .03f &&
            std::abs(velocity.foreground.y) < .0001f, "unexpected shutter test velocity");
        require(maxError < .004f, "wrong shutter radius, sample weights, or axis");
        if (radius > 0) require(changed > .25f, "shutter fixture had no visible high frequency detail");
        if (frames && cap == 24.f) {
            const auto label = "constant-speed-" + std::to_string(int(frequency)) + "hz";
            frames->write(label.c_str(), context, moved, {48, row}, 1.f / frequency, options.shutterBlur);
        }
    };
    for (float frequency : {30.f, 60.f, 120.f}) verify(frequency, 24.f, 6);
    verify(60.f, 2.f, 2);
    // 小数端点取整会落在 ±1 px，但该纹素在 0.6 px 半径之外。
    verify(60.f, .6f, 0);
    // 相邻成功帧时钟未前进时，没有可用帧间隔。
    require(!isShutter(render()), "shutter ran without elapsed simulation time");
    options.time += 1.f / 60.f;
    const auto stationary = render();
    for (int x : probes) {
        require(std::abs(readPixel(*stationary.color, x, row).r - red[x - first]) < .003f, "zero velocity changed a stationary edge");
    }
    options.time += 1.f / 60.f;
    options.jitterPixels = {.25f, 0.f};
    require(!isShutter(render()), "shutter ran with an unsupported jittered grid");
}

void verifyShutterCoverage(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixel& readPixel, ShutterCaptureWriter* frames = nullptr) {
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    Camera camera(glm::vec3(0.f, 0.f, 3.f));
    Scene scene("Shutter foreground coverage");
    ViewerTemporalDemo demo;
    require(demo.initialize(scene, assets), "missing foreground shutter fixture");
    RenderFrameOptions options;
    options.effect = PostProcessEffect::ShutterBlur;
    options.exportSceneVelocity = frames != nullptr;
    options.bloom.enabled = false;
    options.shutterBlur.shutterSeconds = 1.f / 60.f;
    const auto capture = [&](unsigned tick) {
        demo.setTick(scene, tick);
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color, "missing foreground shutter HDR");
        return frame;
    };
    // 终点的前景左缘在 x=38.3，三个探针分别位于近层、邻近远层和更远的静止区域。
    constexpr int row = 21;
    options.resetMotionHistory = true;
    const auto original = capture(60);
    const float center = readPixel(*original.color, 38, row).r;
    const float outside = readPixel(*original.color, 37, row).r;
    const float still = readPixel(*original.color, 36, row).r;
    require(center > 2.9f && outside < 1.f && still < 1.f, "foreground shutter probes did not straddle the panel edge");

    capture(40);
    options.time = 1.f / 60.f;
    options.resetMotionHistory = false;
    const auto swept = capture(60);
    if (frames) frames->write("moving-panel", context, swept, {38, row}, 1.f / 60.f, options.shutterBlur);
    const float foregroundColor = readPixel(*swept.color, 38, row).r;
    const float sweptOutside = readPixel(*swept.color, 37, row).r;
    const float untranslated = readPixel(*swept.color, 36, row).r;
    require(std::abs(foregroundColor - center) < .005f && sweptOutside > outside + .3f &&
        std::abs(untranslated - still) < .005f, "foreground sweep or background isolation failed");
    std::cout << "Shutter panel edge foreground=" << foregroundColor << ", neighboring background=" << outside << " -> " << sweptOutside
              << ", stationary background=" << untranslated << '\n';

    SceneNode* panel = nullptr;
    for (const auto* node : scene.getVisibleMeshNodes()) {
        const auto& meshes = node->getMeshes();
        if (!meshes.empty() && meshes.front()->name == "Moving wire panel") panel = scene.findNode(node->getId());
    }
    require(panel, "missing shutter panel for transparent coverage");
    auto& mesh = *panel->getMeshes().front();
    auto transparent = std::make_shared<MaterialAsset>(*mesh.effectiveMaterialAsset());
    transparent->material.alphaMode = MaterialAlphaMode::Blend;
    transparent->material.opacity = .5f;
    mesh.publishSourceMaterial(transparent);
    options.resetMotionHistory = true;
    options.time += 1.f / 60.f;
    const auto blendOriginal = capture(60);
    const float blendCenter = readPixel(*blendOriginal.color, 38, row).r;
    require(blendCenter > .3f && blendCenter < center, "fixture did not draw a transparent panel");
    capture(40);
    options.time += 1.f / 60.f;
    options.resetMotionHistory = false;
    const auto blendMoved = capture(60);
    require(std::abs(readPixel(*blendMoved.color, 38, row).r - blendCenter) < .005f &&
        std::abs(readPixel(*blendMoved.color, 37, row).r - outside) < .005f, "transparent panel acquired opaque motion");
}

void verifyShutterRotations(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixel& readPixel, ShutterCaptureWriter* frames = nullptr) {
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    constexpr float aspect = 97.f / 61.f;
    Camera camera(glm::vec3(0.f, 0.f, 3.f));
    const float worldUnitsPerPixel = 3.f * std::tan(glm::radians(camera.verticalFov() * .5f)) / 30.5f;
    RenderFrameOptions options;
    options.effect = PostProcessEffect::ShutterBlur;
    options.exportSceneVelocity = frames != nullptr;
    options.bloom.enabled = false;
    options.shutterBlur.shutterSeconds = 1.f / 60.f;
    options.clearColor = glm::vec4(.025f, .025f, .025f, 1.f);

    MeshAsset blade;
    blade.name = "Shutter rotor";
    blade.hasNormals = true;
    const auto quad = [&](float left, float bottom, float right, float top) {
        const auto base = static_cast<unsigned>(blade.vertices.size());
        for (auto p : {glm::vec2(left, bottom), glm::vec2(right, bottom), glm::vec2(right, top), glm::vec2(left, top)}) {
            MeshVertex vertex{};
            vertex.position = glm::vec3(p, 0.f);
            vertex.normal = {0.f, 0.f, 1.f};
            blade.vertices.push_back(vertex);
            blade.localBounds.encapsulate(vertex.position);
        }
        blade.indices.insert(blade.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    };
    quad(-1.f, -.06f, 1.f, .06f);
    quad(-.06f, -.9f, .06f, -.06f);
    quad(-.06f, .06f, .06f, .9f);
    auto bright = std::make_shared<MaterialAsset>();
    bright->material.diffuseColor = glm::vec3(0.f);
    bright->material.emissiveColor = glm::vec3(3.f);
    RenderFrameInput rotor;
    rotor.historyKey = 1;
    auto& instance = rotor.instances.emplace_back();
    instance.key = InstanceKey{1, 0};
    instance.meshResource = mesh_test::upload(assets, "tests:shutter-rotor", blade);
    instance.localBounds = blade.localBounds;
    instance.materialAsset = bright;
    instance.castShadows = false;
    require(instance.meshResource != nullptr, "could not upload shutter rotor");
    const auto render = [&](const auto& input) {
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        endFrame();
        require(frame.color, "missing rotating shutter fixture HDR");
        return frame;
    };

    options.resetMotionHistory = true;
    const auto still = render(rotor);
    const glm::ivec2 bladePixel(64, 30), sweptPixel(64, 28);
    const float baseline = readPixel(*still.color, sweptPixel.x, sweptPixel.y).r;
    require(baseline < .04f && readPixel(*still.color, bladePixel.x, bladePixel.y).r > 2.9f,
        "rotor probes did not straddle the blade");
    const auto rotation = glm::rotate(glm::mat4(1.f), glm::radians(-30.f), glm::vec3(0.f, 0.f, 1.f));
    instance.worldMatrix = rotation;
    render(rotor);
    instance.previousWorldMatrix = rotation;
    instance.worldMatrix = glm::mat4(1.f);
    options.resetMotionHistory = false;
    options.time = 1.f / 60.f;
    const auto spin = render(rotor);
    if (frames) frames->write("rotating-rotor", context, spin, bladePixel, 1.f / 60.f, options.shutterBlur);
    require(spin.sceneVelocity && readPixel(*spin.color, sweptPixel.x, sweptPixel.y).r > baseline + .25f,
        "rotating blade did not sweep into the adjacent pixel");
    const glm::vec2 worldXY = (glm::vec2(bladePixel) + .5f - glm::vec2(48.5f, 30.5f)) * worldUnitsPerPixel;
    const auto previousXY = glm::vec2(rotation * glm::vec4(worldXY, 0.f, 1.f));
    const auto expectedSpin = (worldXY - previousXY) / worldUnitsPerPixel;
    const auto measuredSpin = sampleFrameTexture(context, assets, *spin.sceneVelocity, bladePixel, beginFrame, endFrame, readPixel);
    require(glm::length(glm::vec2(measuredSpin.foreground) * glm::vec2(97, 61) - expectedSpin) < .03f,
        "rotor shutter trajectory disagreed with the projected blade rotation");

    // 相机保持在同一位置，从固定三角形读取前后偏航造成的投影位移。
    auto world = display_tests::createEdgeScene(assets);
    world.historyKey = 2;
    for (std::size_t i = 0; i < world.instances.size(); ++i) {
        auto& item = world.instances[i];
        item.key = InstanceKey{2, i};
        item.previousWorldMatrix = item.worldMatrix;
    }
    options.resetMotionHistory = true;
    const auto reference = render(world);
    constexpr int row = 24;
    constexpr std::array columns{33, 35, 37, 39, 41, 43, 45, 47};
    std::array<float, columns.size()> referenceColors{};
    for (std::size_t i = 0; i < columns.size(); ++i)
        referenceColors[i] = readPixel(*reference.color, columns[i], row).r;

    camera.setOrientation(-98.f, 0.f);
    const auto priorView = camera.getView(aspect);
    render(world);
    options.resetMotionHistory = false;
    options.time += 1.f / 60.f;
    camera.setOrientation(-90.f, 0.f);
    const auto yaw = render(world);
    require(yaw.sceneVelocity, "camera rotation did not produce a velocity texture");
    float yawColorChange = 0.f;
    for (std::size_t i = 0; i < columns.size(); ++i)
        yawColorChange = (std::max)(yawColorChange, std::abs(readPixel(*yaw.color, columns[i], row).r - referenceColors[i]));
    constexpr int x = 31, y = 24;
    if (frames) frames->write("camera-yaw", context, yaw, {x, y}, 1.f / 60.f, options.shutterBlur);
    const glm::vec2 ndc = 2.f * (glm::vec2(x, y) + .5f) / glm::vec2(97, 61) - 1.f;
    const glm::vec2 worldAtProbe = (glm::vec2(x, y) + .5f - glm::vec2(48.5f, 30.5f)) * worldUnitsPerPixel;
    const auto priorClip = priorView.viewProjection() * glm::vec4(worldAtProbe, 0.f, 1.f);
    const auto yawVelocity = sampleFrameTexture(context, assets, *yaw.sceneVelocity, {x, y}, beginFrame, endFrame, readPixel);
    const auto expectedYaw = (ndc - glm::vec2(priorClip) / priorClip.w) * .5f * glm::vec2(97, 61);
    require(glm::length(glm::vec2(yawVelocity.foreground) * glm::vec2(97, 61) - expectedYaw) < .03f &&
        yawColorChange > .05f, "pure camera rotation did not produce the expected geometry motion");
    std::cout << "Shutter rotor velocity=" << expectedSpin.x << ',' << expectedSpin.y
              << " px, yaw velocity=" << expectedYaw.x << ',' << expectedYaw.y
              << " px, largest HDR change=" << yawColorChange << '\n';
}

void verifyShutterSampleBudget(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixel& readPixel) {
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    Camera camera(glm::vec3(0.f, 0.f, 3.f));
    const float worldUnitsPerPixel = 2.6f * std::tan(glm::radians(camera.verticalFov() * .5f)) / 30.5f;
    RenderFrameInput input;
    input.historyKey = 1;
    const auto addPixels = [&](const char* name, const glm::vec3& emission, std::initializer_list<glm::ivec2> pixels) {
        MeshAsset asset;
        asset.name = name;
        asset.hasNormals = true;
        for (const auto p : pixels) {
            const auto base = static_cast<unsigned>(asset.vertices.size());
            for (auto corner : {glm::vec2(0, 0), glm::vec2(1, 0), glm::vec2(1, 1), glm::vec2(0, 1)}) {
                MeshVertex vertex{};
                const auto xy = (glm::vec2(p) + corner - glm::vec2(48.5f, 30.5f)) * worldUnitsPerPixel;
                vertex.position = glm::vec3(xy, .4f);
                vertex.normal = {0.f, 0.f, 1.f};
                asset.vertices.push_back(vertex);
                asset.localBounds.encapsulate(vertex.position);
            }
            asset.indices.insert(asset.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        }
        auto material = std::make_shared<MaterialAsset>();
        material->material.diffuseColor = glm::vec3(0.f);
        material->material.emissiveColor = emission;
        const auto slot = input.instances.size();
        auto& instance = input.instances.emplace_back();
        instance.key = InstanceKey{1, slot};
        instance.meshResource = mesh_test::upload(assets, name, asset);
        instance.materialAsset = material;
        instance.localBounds = asset.localBounds;
        instance.castShadows = false;
        require(instance.meshResource != nullptr, "could not upload shutter budget fixture");
    };
    // 种子在中心的对角邻点，绿色只出现在水平轨迹的 ±4 px 上。
    addPixels("tests:shutter-diagonal-seed", {3.f, 0.f, 0.f}, {{49, 31}});
    addPixels("tests:shutter-axis-endpoints", {0.f, 3.f, 0.f}, {{44, 30}, {52, 30}});
    RenderFrameOptions options;
    options.effect = PostProcessEffect::ShutterBlur;
    options.bloom.enabled = false;
    options.shutterBlur.shutterSeconds = 1.f / 60.f;
    options.shutterBlur.samples = 3;
    options.clearColor = glm::vec4(.025f, .025f, .025f, 1.f);
    const auto render = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        endFrame();
        require(frame.color, "missing shutter budget fixture HDR");
        return frame;
    };
    const auto reference = render();
    require(readPixel(*reference.color, 49, 31).r > 2.99f && readPixel(*reference.color, 44, 30).g > 2.99f &&
        readPixel(*reference.color, 52, 30).g > 2.99f, "shutter budget fixture missed the seed or endpoints");

    options.resetMotionHistory = true;
    for (auto& instance : input.instances) instance.worldMatrix[3].x = -8.f * worldUnitsPerPixel;
    render();
    for (auto& instance : input.instances) {
        instance.previousWorldMatrix = instance.worldMatrix;
        instance.worldMatrix[3].x = 0.f;
    }
    options.resetMotionHistory = false;
    options.time = 1.f / 60.f;
    const glm::vec3 actual(readPixel(*render().color, 48, 30));
    // 种子距水平轨迹 1 px，所以覆盖权重为 0.5。剩余预算放不下一对端点。
    const auto expected = (glm::vec3(.025f) + .5f * glm::vec3(3.f, 0.f, 0.f)) / 1.5f;
    std::cout << "Shutter off-axis seed budget RGB=" << actual.r << ',' << actual.g << ',' << actual.b << '\n';
    require(glm::length(actual - expected) < .004f, "off-axis shutter seed exceeded the color sample budget");
}

void verifyRenderScale(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixel& readPixel) {
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    auto input = display_tests::createEdgeScene(assets);
    input.historyKey = 1;
    Camera camera(glm::vec3(0.f, 0.f, 3.f));
    RenderFrameOptions options;
    options.display.enabled = true;
    options.display.antiAliasing = DisplayAntiAliasing::FXAA;
    options.exportSceneDepth = true;
    const auto render = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        endFrame();
        require(frame.color && frame.displayColor && frame.sceneDepth, "scaled frame omitted a required output");
        return frame;
    };
    const auto verifyExtents = [](const RenderedFrame& frame, glm::ivec2 scene, glm::ivec2 display) {
        require(frame.sceneExtent == scene && frame.displayExtent == display &&
            glm::ivec2(frame.color->width(), frame.color->height()) == scene &&
            glm::ivec2(frame.sceneDepth->width(), frame.sceneDepth->height()) == scene &&
            glm::ivec2(frame.displayColor->width(), frame.displayColor->height()) == display,
            "scene and display texture grids did not follow the requested dimensions");
    };
    const auto native = render();
    verifyExtents(native, {97, 61}, {97, 61});
    const auto nativeProjection = native.view.projection;
    options.renderScale = .67f;
    options.jitterPixels = {.25f, -.125f};
    const auto scaled = render();
    verifyExtents(scaled, {65, 41}, {97, 61});
    require(scaled.view.projection == nativeProjection &&
        scaled.viewHistoryStatus == ViewHistoryStatus::TargetChanged && !scaled.previousStableView,
        "scene scale changed the display aspect or retained incompatible history");

    // 斜边夹具位于 z=0，深度探针为场景网格的整数坐标。
    const glm::ivec2 probe(23, 16);
    const auto depth = sampleFrameTexture(context, assets, *scaled.sceneDepth, probe, beginFrame, endFrame, readPixel);
    const auto world = scaled.worldPositionFromDepth(probe, depth.foreground.r);
    require(world && std::abs(world->z) < .003f, "scaled depth no longer reconstructs the fixture plane");
    const auto clip = scaled.view.viewProjection() * glm::vec4(*world, 1.f);
    const auto reconstructedPixel = (.5f + .5f * glm::vec2(clip) / clip.w) * glm::vec2(scaled.sceneExtent) + scaled.jitterPixels;
    require(glm::length(reconstructedPixel - (glm::vec2(probe) + .5f)) < .003f,
        "scaled depth used the display grid for jitter or inverse projection");

    options.renderScale = .671f;
    const auto sameGrid = render();
    require(sameGrid.previousSampling && sameGrid.previousSampling->extent == glm::ivec2(65, 41),
        "equivalent rounded requests reset the scene history");
    options.renderScale = std::numeric_limits<float>::quiet_NaN();
    const auto restored = render();
    verifyExtents(restored, {97, 61}, {97, 61});
    require(restored.viewHistoryStatus == ViewHistoryStatus::TargetChanged,
        "restoring native size retained incompatible scene history");

    options.renderScale = .67f;
    options.upscaler = UpscalerMode::NativeTaa;
    options.exportColorClippedHistory = true;
    options.temporalDebug = TemporalDebugView::Velocity;
    const auto debug = render();
    verifyExtents(debug, {65, 41}, {97, 61});
    require(debug.nativeTaaApplied && debug.foregroundMotion &&
        debug.displayColor->desc().debugName.find("display/temporal-debug:") == 0,
        "scaled TAA diagnostics did not publish a display-size texture");

    // 放大斜边夹具，使左侧边缘探针落在前后两帧的同一平面上。
    auto& edge = input.instances.front();
    edge.key = InstanceKey{1, 0};
    const auto wide = glm::scale(glm::translate(glm::mat4(1.f), {2.f, 0.f, 0.f}), {8.f, 8.f, 1.f});
    constexpr float motionUV = .006f;
    const float displacement = 2.f * motionUV * 3.f / nativeProjection[0][0];
    edge.worldMatrix = glm::translate(glm::mat4(1.f), {-displacement, 0.f, 0.f}) * wide;
    options.resetMotionHistory = true;
    options.temporalDebug = TemporalDebugView::Rejection;
    render();
    options.resetMotionHistory = false;
    edge.previousWorldMatrix = edge.worldMatrix;
    edge.worldMatrix = wide;
    const auto edgeFrame = render();
    require(edgeFrame.foregroundMotion && edgeFrame.depthValidatedSceneHistory,
        "scaled edge probe omitted motion or validated history");
    const float motion = readPixel(*edgeFrame.foregroundMotion, 0, 20).r;
    const auto history = readPixel(*edgeFrame.depthValidatedSceneHistory, 0, 20);
    const auto rejection = glm::vec3(readPixel(*edgeFrame.displayColor, 0, 30));
    require(motion > .5f / 97.f && motion < .5f / 65.f && history.a > 0.f,
        "scaled edge fixture did not place the two grids on opposite sides of the motion boundary");
    std::cout << "Scaled reprojection edge: velocity=" << motion << ", history depth=" << history.a
        << ", rejection RGB=" << rejection.r << ',' << rejection.g << ',' << rejection.b << '\n';
    require(rejection == glm::vec3(0, 1, 0), "scaled rejection disagreed with accepted scene-grid history");
    std::cout << "Render scale: 97x61 display, 65x41 scene and depth, TAA debug 97x61\n";
}

void verifyUpscaleMipBias(RenderContext& context, AssetManager& assets, Renderer& renderer, const Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    TextureDesc desc;
    desc.debugName = "TAAU mip selection fixture";
    desc.width = desc.height = 64;
    desc.usage = TextureUsage::Sampled | TextureUsage::ColorAttachment;
    desc.sampler.mipmapMode = MipmapMode::Nearest;
    desc.mipLevels = 3;
    // 上传生成完整的三级内容，只清除第 0、2 级。后续 TAAU 必须采到上传生成的第 1 级。
    std::vector<std::array<unsigned char, 4>> source(64 * 64, {191, 64, 128, 255});
    auto upload = context.submitTexture(desc, {source.data(), source.size() * sizeof(source.front())});
    require(upload != nullptr, "missing mip bias upload");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!upload->ready() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    std::shared_ptr<Texture2D> mipTexture = upload->take();
    require(mipTexture != nullptr, "missing mip bias fixture texture");
    upload.reset();
    beginFrame();
    for (std::uint32_t level : {0u, 2u}) {
        FrameBufferInfo framebuffer;
        auto& color = framebuffer.colorAttachments.emplace_back();
        color.texture = mipTexture.get();
        color.subresource.mipLevel = level;
        color.clearColor = glm::vec4(0.f);
        require(context.beginRendering(framebuffer), "could not initialize mip bias fixture");
        context.endRendering();
    }
    require(context.transitionTexture(*mipTexture, TextureAccess::ShaderSample, {}), "could not sample mip bias fixture");
    endFrame();

    // 64 纹素覆盖约 16 场景像素，原生选 mip 2。0.67 的负偏移使最近 mip 改为 1。
    const auto projection = camera.getView(97.f / 61.f).projection;
    const auto halfSize = glm::vec2(48.f) / (glm::vec2(65, 41) * glm::vec2(projection[0][0], projection[1][1]));
    MeshAsset quad;
    quad.hasNormals = true;
    quad.hasTexCoords = true;
    for (const auto corner : {glm::vec2(-1, -1), {1, -1}, {1, 1}, {-1, 1}}) {
        MeshVertex vertex{};
        vertex.position = glm::vec3(corner * halfSize, 0.f);
        vertex.normal = {0, 0, 1};
        vertex.texCoords = .5f * (corner + 1.f);
        quad.vertices.push_back(vertex);
        quad.localBounds.encapsulate(vertex.position);
    }
    quad.indices = {0, 1, 2, 0, 2, 3};
    RenderFrameInput input;
    input.historyKey = 2;
    auto& instance = input.instances.emplace_back();
    instance.key = InstanceKey{2, 0};
    instance.meshResource = mesh_test::upload(assets, "tests:taau-mip-selection", quad);
    auto material = std::make_shared<MaterialAsset>();
    material->material.alphaMode = MaterialAlphaMode::Mask;
    material->material.diffuseColor = glm::vec3(0);
    material->material.emissiveColor = glm::vec3(1);
    material->material.setDiffuseMap(mipTexture);
    material->material.setEmissiveMap(mipTexture);
    instance.materialAsset = material;
    instance.localBounds = quad.localBounds;
    instance.previousWorldMatrix = instance.worldMatrix;

    RenderFrameOptions options;
    options.renderScale = .67f;
    options.exportSceneDepth = options.exportNormalRoughness = true;
    const auto draw = [&](UpscalerMode mode) {
        options.upscaler = mode;
        beginFrame();
        const auto f = renderer.renderFrame(input, camera, options);
        endFrame();
        require(f.color && f.sceneDepth && f.sceneVelocityValidity && f.sceneNormalRoughness,
            "mip fixture did not publish the material passes");
        return f;
    };
    const auto native = draw(UpscalerMode::NativeTaa);
    require(native.appliedUpscaler == UpscalerMode::NativeTaa && readPixel(*native.color, 32, 20).r == 0.f &&
        readPixel(*native.sceneNormalRoughness, 32, 20).a == 0.f,
        "unbiased material passes did not select the masked mip");
    draw(UpscalerMode::Taau);
    const auto upscaled = draw(UpscalerMode::Taau);
    const auto color = glm::vec3(readPixel(*upscaled.color, 48, 30));
    const float depth = sampleFrameTexture(context, assets, *upscaled.sceneDepth, {32, 20}, beginFrame, endFrame, readPixel).foreground.r;
    const float velocityValid = readPixel(*upscaled.sceneVelocityValidity, 32, 20).r;
    const float normalValid = readPixel(*upscaled.sceneNormalRoughness, 32, 20).a;
    std::cout << "TAAU mip: red=" << color.r << ", depth=" << depth << ", valid motion/normal=" << velocityValid << '/' << normalValid << '\n';
    require(upscaled.appliedUpscaler == UpscalerMode::Taau && glm::length(color - glm::vec3(.75f, .25f, .5f)) < .006f &&
        depth < 1.f && velocityValid == 1.f && normalValid == 1.f,
        "TAAU mip bias disagreed between color, masked depth and surface passes");
    require(readPixel(*draw(UpscalerMode::NativeTaa).color, 32, 20).r == 0.f, "TAAU mip bias persisted after switching away");

    input.historyKey = 0;
    const auto untracked = draw(UpscalerMode::Taau);
    const float fallbackColor = readPixel(*untracked.color, 32, 20).r;
    const float fallbackDepth = sampleFrameTexture(context, assets, *untracked.sceneDepth, {32, 20}, beginFrame, endFrame, readPixel).foreground.r;
    const float fallbackNormal = readPixel(*untracked.sceneNormalRoughness, 32, 20).a;
    std::cout << "TAAU untracked fallback mip: red=" << fallbackColor << ", depth=" << fallbackDepth << ", normal=" << fallbackNormal << '\n';
    require(untracked.appliedUpscaler == UpscalerMode::Spatial && untracked.upscalerFallback == UpscalerFallback::UntrackedWorld &&
        fallbackColor == 0.f && fallbackDepth == 1.f && fallbackNormal == 0.f,
        "untracked spatial fallback used the TAAU material mip bias");
}

void verifyTemporalUpscale(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixel& readPixel) {
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    Camera camera({0, 0, 3});
    auto input = display_tests::createEdgeScene(assets);
    input.historyKey = 1;
    auto& instance = input.instances.front();
    instance.key = InstanceKey{1, 0};
    const auto wide = glm::scale(glm::translate(glm::mat4(1.f), {2.f, 0.f, 0.f}), {8.f, 8.f, 1.f});
    // 运动大于首个显示像素中心的 U 值、小于首个场景像素中心的 U 值。
    constexpr float motionUV = .006f;
    const auto projection = camera.getView(97.f / 61.f).projection;
    const float displacement = 2.f * motionUV * 3.f / projection[0][0];
    instance.worldMatrix = glm::translate(glm::mat4(1.f), {-displacement, 0.f, 0.f}) * wide;
    RenderFrameOptions options;
    options.display.enabled = options.exportSceneDepth = true;
    options.sceneSamples = 4;
    options.upscaler = UpscalerMode::Taau;
    options.exportColorClippedHistory = true;
    options.renderScale = .67f;
    options.temporalDebug = TemporalDebugView::Rejection;

    const auto draw = [&] {
        beginFrame();
        const auto f = renderer.renderFrame(input, camera, options);
        endFrame();
        require(f.color && f.sceneDepth && f.foregroundMotion && f.displayColor && f.currentSceneHistory &&
            f.temporalResolvedHistory && f.temporalFeedback && f.sceneSamples == 1, "TAAU frame missed a required stage");
        const auto size = [](const Texture2D* t) { return glm::ivec2(t->width(), t->height()); };
        require(size(f.sceneDepth) == f.sceneExtent && size(f.foregroundMotion) == f.sceneExtent &&
            size(f.color) == f.displayExtent && size(f.displayColor) == f.displayExtent &&
            size(f.currentSceneHistory) == f.displayExtent && size(f.temporalResolvedHistory) == f.displayExtent &&
            size(f.temporalFeedback) == f.displayExtent, "TAAU stages used the wrong pixel grid");
        return f;
    };
    const auto readFeedback = [&](const RenderedFrame& frame) {
        return glm::vec2(sampleFrameTexture(context, assets, *frame.temporalFeedback, {8, 30}, beginFrame, endFrame, readPixel).foreground);
    };
    const auto verifySeed = [&](const RenderedFrame& frame, ViewHistoryStatus status) {
        require(frame.viewHistoryStatus == status && !frame.previousSceneHistory &&
            readFeedback(frame) == glm::vec2(0, 1) &&
            readPixel(*frame.currentSceneHistory, 8, 30) == readPixel(*frame.temporalResolvedHistory, 8, 30),
            "TAAU reset did not start from the current reconstruction");
    };

    const auto seed = draw();
    require(seed.appliedUpscaler == UpscalerMode::Taau && !seed.nativeTaaApplied && seed.sceneExtent == glm::ivec2(65, 41),
        "lower-resolution frame did not apply TAAU");
    verifySeed(seed, ViewHistoryStatus::FirstFrame);
    float peakDetailChange = 0.f;
    for (int x = 25; x <= 35; ++x) {
        const auto resolved = [&](int offsetX, int offsetY) {
            return readPixel(*seed.temporalResolvedHistory, x + offsetX, 30 + offsetY).r;
        };
        const float center = resolved(0, 0);
        const std::array<float, 4> nearby{resolved(-1, 0), resolved(1, 0), resolved(0, -1), resolved(0, 1)};
        const float average = (nearby[0] + nearby[1] + nearby[2] + nearby[3]) * .25f;
        const float expected = std::clamp(center + .15f * (center - average),
            (std::min)(center, *std::min_element(nearby.begin(), nearby.end())),
            (std::max)(center, *std::max_element(nearby.begin(), nearby.end())));
        require(std::abs(readPixel(*seed.color, x, 30).r - expected) < .001f, "TAAU output sharpened beyond its local range");
        peakDetailChange = (std::max)(peakDetailChange, std::abs(expected - center));
    }
    std::cout << "TAAU bounded detail delta=" << peakDetailChange << '\n';
    require(peakDetailChange > .01f, "TAAU edge fixture did not exercise sharpening outside the history");
    instance.previousWorldMatrix = instance.worldMatrix;
    instance.worldMatrix = wide;
    options.bloom.enabled = true;
    const auto moving = draw();
    require(moving.previousSceneHistory && moving.depthValidatedSceneHistory &&
        moving.color->desc().debugName.find("post/bloom:") == 0, "TAAU history or Bloom output was unavailable");
    const auto inside = readPixel(*moving.depthValidatedSceneHistory, 8, 30);
    const auto outside = readPixel(*moving.depthValidatedSceneHistory, 0, 30);
    const auto feedback = readFeedback(moving);
    require(inside.a > 0.f && outside == glm::vec4(0) && feedback.g == 2.f && feedback.r > .45f &&
        glm::vec3(readPixel(*moving.displayColor, 0, 30)) == glm::vec3(1, 0, 0) &&
        glm::vec3(readPixel(*moving.displayColor, 8, 30)) == glm::vec3(0, 1, 0), "TAAU did not reproject or reject on the display grid");
    std::cout << "TAAU edge: inside depth=" << inside.a << ", outside=" << outside.a << ", weight=" << feedback.r << '\n';

    instance.previousWorldMatrix = instance.worldMatrix;
    options.renderScale = .671f;
    require(draw().viewHistoryStatus == ViewHistoryStatus::Continuous, "equivalent TAAU size dropped display history");
    options.renderScale = .5f;
    verifySeed(draw(), ViewHistoryStatus::TargetChanged);
    options.resetMotionHistory = true;
    verifySeed(draw(), ViewHistoryStatus::ExplicitReset);
    options.resetMotionHistory = false;
    options.renderScale = 1.f;
    const auto native = draw();
    verifySeed(native, ViewHistoryStatus::TargetChanged);
    require(native.appliedUpscaler == UpscalerMode::NativeTaa && native.nativeTaaApplied &&
        native.upscalerFallback == UpscalerFallback::MatchingExtent, "matching grids did not select native TAA");

    verifyTemporalReactivity(context, assets, renderer, camera, beginFrame, endFrame, readPixel, .67f);
    verifyUpscaleMipBias(context, assets, renderer, camera, beginFrame, endFrame, readPixel);
}

void verifyExternalUpscalerFallback(RenderContext& context, UpscalerAvailability expectedAvailability,
    const FrameCallback& beginFrame, const FrameCallback& endFrame) {
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    auto input = display_tests::createEdgeScene(assets);
    input.historyKey = 1;
    const Camera camera({0, 0, 3});
    RenderFrameOptions options;
    options.renderScale = .67f;
    options.display.enabled = true;
    options.sceneSamples = 4;
    bool first = true;
    for (const auto mode : {UpscalerMode::Fsr, UpscalerMode::Dlss, UpscalerMode::Xess}) {
        const auto availability = renderer.upscalerAvailability(mode);
        if (context.backend() == RenderBackend::Vulkan && availability == UpscalerAvailability::Available) continue;
        options.upscaler = mode;
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        endFrame();
        require((availability == expectedAvailability || (context.backend() == RenderBackend::Vulkan &&
            (availability == UpscalerAvailability::DeviceUnsupported || availability == UpscalerAvailability::RuntimeUnavailable ||
            availability == UpscalerAvailability::DeviceRequirementsUnavailable))) &&
            frame.requestedUpscaler == mode &&
            frame.requestedUpscalerAvailability == availability && frame.appliedUpscaler == UpscalerMode::NativeTaa &&
            frame.nativeTaaApplied && frame.sceneSamples == 1 && frame.color && frame.color->width() == 65 &&
            frame.currentSceneHistory && frame.temporalFeedback && frame.temporalFeedback->width() == 65 &&
            frame.displayColor && frame.displayColor->width() == 97,
            "external mode did not execute the native TAA fallback with distinct request and status");
        require(first || frame.viewHistoryStatus == ViewHistoryStatus::Continuous,
            "switching vendor requests reset the still-active native TAA history");
        std::cout << upscalerModeText(mode) << " -> " << upscalerModeText(frame.appliedUpscaler)
            << ": " << upscalerAvailabilityText(frame.requestedUpscalerAvailability) << '\n';
        first = false;
    }
}

void captureUpscaleComparison(const std::filesystem::path& directory, const char* name,
    VulkanRenderContext& context, const RenderedFrame& frame) {
    if (directory.empty()) return;
    const auto writePpm = [&](const std::string& nameSuffix, const Texture2D& texture, const auto& encode) {
        const auto pixels = context.readColorPixels(texture);
        std::ofstream image(directory / (name + nameSuffix + ".ppm"), std::ios::binary);
        image << "P6\n" << texture.width() << ' ' << texture.height() << "\n255\n";
        for (auto y = texture.height(); y-- > 0;) {
            for (unsigned x = 0; x < texture.width(); ++x) {
                const auto rgb = glm::clamp(encode(pixels[std::size_t(y) * texture.width() + x]), glm::vec3(0.f), glm::vec3(1.f));
                for (int channel = 0; channel < 3; ++channel) image.put(static_cast<char>(std::lround(255.f * rgb[channel])));
            }
        }
        image.close();
        require(static_cast<bool>(image), "could not write external upscale comparison");
    };
    writePpm("-display", *frame.displayColor, [](glm::vec4 display) { return glm::vec3(display); });
    writePpm("-motion", *frame.sceneVelocity, [&](glm::vec4 uv) {
        const auto pixels = glm::vec2(uv) * glm::vec2(frame.sceneExtent);
        // 中性灰 RG 表示零速度。红、绿每偏移 0.5 分别对应 X、Y 方向的 8 px/帧。
        return glm::vec3(.5f + pixels / 16.f, glm::length(pixels) / 8.f);
    });
    if (frame.externalReactiveMask) {
        writePpm("-response", *frame.externalReactiveMask, [](glm::vec4 mask) { return glm::vec3(mask.r); });
    }
}

void verifySdkUpscale(VulkanRenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    UpscalerMode mode, const std::filesystem::path& captureDirectory) {
    if (!captureDirectory.empty()) std::filesystem::create_directories(captureDirectory);
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(321, 241);
    auto input = display_tests::createEdgeScene(assets);
    auto& instance = input.instances.front();
    instance.key = InstanceKey{1, 0};
    instance.previousWorldMatrix = instance.worldMatrix;
    input.historyKey = 1;
    Camera camera({0, 0, 3});
    RenderFrameOptions options;
    options.clearColor = {.08f, .12f, .16f, 1.f};
    options.renderScale = .67f;
    options.upscaler = mode;
    options.display.enabled = true;
    options.exportSceneDepth = true;
    const auto draw = [&] {
        options.time += 1.f / 60.f;
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        endFrame();
        require(frame.color && (!options.display.enabled || frame.displayColor) && frame.sceneDepth && frame.sceneVelocity,
            "external upscale fixture did not publish its display and scene buffers");
        std::cout << upscalerModeText(mode) << " frame scene=" << frame.sceneExtent.x << 'x' << frame.sceneExtent.y
            << " display=" << frame.displayExtent.x << 'x' << frame.displayExtent.y << " mode="
            << upscalerModeText(frame.appliedUpscaler) << " reason=" << upscalerFallbackText(frame.upscalerFallback) << '\n';
        return frame;
    };
    const auto verifyOutput = [&](const RenderedFrame& frame, ViewHistoryStatus status) {
        require(frame.requestedUpscalerAvailability == UpscalerAvailability::Available &&
            frame.appliedUpscaler == mode && frame.upscalerFallback == UpscalerFallback::None &&
            frame.viewHistoryStatus == status && !frame.nativeTaaApplied &&
            frame.color->desc().debugName == "external upscale output" &&
            glm::ivec2(frame.color->width(), frame.color->height()) == frame.displayExtent,
            "Vulkan SDK did not publish its own display-resolution color");
        const auto expectedFormat = mode == UpscalerMode::Xess ? TextureFormat::RGBA32_Float : TextureFormat::RGBA16_Float;
        require(frame.color->desc().format == expectedFormat, "SDK output format disagrees with its color contract");
        if (mode == UpscalerMode::Dlss) require(hasUsage(frame.color->desc().usage, TextureUsage::TransferDestination),
            "DLSS output cannot be cleared by NGX");
        // 背景和三角形内部颜色取自场景清屏值和固定的线性自发光。
        const auto background = context.readColorPixel(*frame.color, 10, 10);
        const auto interior = context.readColorPixel(*frame.color, 102, 76);
        std::cout << upscalerModeText(mode) << " HDR probes background r=" << background.r << " interior r=" << interior.r << '\n';
        require(glm::length(glm::vec3(background) - glm::vec3(options.clearColor)) < .035f &&
            glm::length(glm::vec3(interior) - glm::vec3(3.f)) < .15f, "SDK output does not contain the scene's linear HDR colors");
    };
    const std::string prefix = mode == UpscalerMode::Fsr ? "fsr" : (mode == UpscalerMode::Xess ? "xess" : "dlss");
    const auto capture = [&](const char* suffix, const RenderedFrame& frame) {
        captureUpscaleComparison(captureDirectory, (prefix + suffix).c_str(), context, frame);
    };
    const auto initial = draw();
    verifyOutput(initial, ViewHistoryStatus::FirstFrame);
    capture("-067", initial);
    const glm::vec3 displacement{.06f, .04f, 0.f};
    const auto moved = glm::translate(instance.worldMatrix, displacement);
    instance.previousWorldMatrix = instance.worldMatrix;
    instance.worldMatrix = moved;
    const auto continuous = draw();
    verifyOutput(continuous, ViewHistoryStatus::Continuous);
    require(continuous.color == initial.color, "continuous SDK frame did not exercise reuse of its output image");
    const glm::vec2 scale(continuous.sceneExtent);
    const glm::ivec2 probe(glm::vec2(102.5f, 76.5f) * scale / glm::vec2(continuous.displayExtent) + continuous.jitterPixels);
    const auto measured = glm::vec2(context.readColorPixel(*continuous.sceneVelocity, probe.x, probe.y)) * scale;
    // 物体位于相机前 3 单位，NDC 位移到 UV 时再除以 2。
    const auto expected = glm::vec2(displacement.x * continuous.view.projection[0][0],
        displacement.y * continuous.view.projection[1][1]) * scale / 6.f;
    std::cout << upscalerModeText(mode) << " motion current-to-previous scene px=" << -measured.x << ',' << -measured.y
        << " jitter scene px=" << continuous.jitterPixels.x << ',' << continuous.jitterPixels.y << '\n';
    require(glm::length(expected - measured) < .02f && continuous.jitterPixels != glm::vec2(0),
        "SDK fixture motion or jitter did not match the scene transformation");
    capture("-067-motion", continuous);
    instance.previousWorldMatrix = moved;
    // 321×241 / 215×161 对应 ceil(8 × 1.497²) = 18 个相位。
    for (unsigned phase = 2; phase < 18; ++phase) {
        const auto frame = draw();
        require(frame.appliedUpscaler == mode && frame.jitterPixels != initial.jitterPixels,
            "external upscaler repeated jitter before the calculated phase count");
    }
    require(draw().jitterPixels == initial.jitterPixels, "external upscaler did not wrap its 18-phase jitter");
    camera.setPosition({.015f, -.012f, 3.f});
    options.resetMotionHistory = true;
    const auto cut = draw();
    verifyOutput(cut, ViewHistoryStatus::ExplicitReset);
    require(glm::vec2(context.readColorPixel(*cut.sceneVelocity, probe.x, probe.y)) == glm::vec2(0),
        "SDK cut retained old scene motion");
    capture("-067-cut", cut);
    options.resetMotionHistory = false;
    options.renderScale = .5f;
    const auto scaled = draw();
    verifyOutput(scaled, ViewHistoryStatus::TargetChanged);
    capture("-050", scaled);
    if (mode == UpscalerMode::Xess || mode == UpscalerMode::Dlss) {
        // 0.10 小于 SDK 最宽质量档的最小输入倍率，设置层仍需发布同帧回退。
        options.renderScale = .10f;
        const auto rejected = draw();
        require(rejected.appliedUpscaler == UpscalerMode::NativeTaa && rejected.nativeTaaApplied &&
            rejected.upscalerFallback == UpscalerFallback::ExternalInputsUnavailable &&
            rejected.color->width() == rejected.sceneExtent.x, "unsupported SDK scale did not fall back in the same frame");
        capture("-010-fallback", rejected);
        options.renderScale = .67f;
        verifyOutput(draw(), ViewHistoryStatus::TargetChanged);
    }
    options.renderScale = 1.f;
    const auto native = draw();
    require(native.appliedUpscaler == UpscalerMode::NativeTaa && native.nativeTaaApplied &&
        native.upscalerFallback == UpscalerFallback::MatchingExtent, "matching extent did not use native TAA");
    captureUpscaleComparison(captureDirectory, "native-100", context, native);
    options.renderScale = .67f;
    // 直接读回 SDK 写入的 GENERAL 图像，覆盖未经过显示采样的宿主用法。
    if (mode == UpscalerMode::Dlss) options.display.enabled = false;
    const auto fixed = draw();
    verifyOutput(fixed, ViewHistoryStatus::TargetChanged);
    const auto verifyMask = [&](const RenderedFrame& frame, bool includesTransparent) {
        if (mode == UpscalerMode::Dlss) {
            require(!frame.externalReactiveMask, "DLSS should follow the current model's mask contract");
            return;
        }
        require(frame.externalReactiveMask &&
            frame.externalReactiveMask->desc().format == TextureFormat::R8_UNorm &&
            glm::ivec2(frame.externalReactiveMask->width(), frame.externalReactiveMask->height()) == frame.sceneExtent,
            "external response mask has the wrong format or grid");
        const auto pixels = context.readColorPixels(*frame.externalReactiveMask);
        const auto response = std::count_if(pixels.begin(), pixels.end(), [](glm::vec4 p) { return p.r > .49f; });
        require(includesTransparent ? response > 0 && std::size_t(response) < pixels.size() : response == 0,
            "response mask disagrees with the visible transparent coverage");
        std::cout << upscalerModeText(mode) << " reactive mask px=" << response << '/' << pixels.size() << '\n';
    };
    verifyMask(fixed, false);
    options.display.enabled = true;
    auto glass = input.instances.front();
    glass.key = InstanceKey{1, 1};
    auto material = std::make_shared<MaterialAsset>();
    material->material.alphaMode = MaterialAlphaMode::Blend;
    material->material.opacity = .4f;
    material->material.emissiveColor = {.4f, .1f, .05f};
    glass.materialAsset = std::move(material);
    glass.worldMatrix = glm::translate(glass.worldMatrix, {0.f, 0.f, .1f});
    glass.previousWorldMatrix.reset();
    input.instances.push_back(std::move(glass));
    const auto transparent = draw();
    require(transparent.appliedUpscaler == mode && transparent.upscalerFallback == UpscalerFallback::None,
        "SDK did not publish the scene with a visible transparent object");
    verifyMask(transparent, true);
    capture("-067-transparent", transparent);
    auto& offscreen = input.instances.back();
    offscreen.worldMatrix = glm::translate(offscreen.worldMatrix, {20.f, 0.f, 0.f});
    verifyMask(draw(), false);
    // 延迟 GPU 计时达到八个样本后下降 1/16。选低预算以稳定触发首个自动档位。
    options.dynamicResolution = {true, .5f, .0001f};
    double priorMean = 0.;
    bool switched = false;
    for (unsigned index = 0; index < 48; ++index) {
        const auto frame = draw();
        require(frame.appliedUpscaler == mode && frame.dynamicResolution.enabled && frame.dynamicResolution.gpuTimingAvailable &&
            frame.displayExtent == glm::ivec2(321, 241), "dynamic scale disrupted the external SDK or its output extent");
        if (frame.dynamicResolution.meanGpuMs) priorMean = *frame.dynamicResolution.meanGpuMs;
        if (frame.sceneExtent == glm::ivec2(215, 161)) continue;
        require(index >= 8 && frame.sceneExtent == glm::ivec2(195, 146) &&
            frame.viewHistoryStatus == ViewHistoryStatus::TargetChanged && !frame.previousStableView,
            "automatic SDK scale change did not take the first bounded step or kept stale history");
        verifyOutput(frame, ViewHistoryStatus::TargetChanged);
        std::cout << upscalerModeText(mode) << " GPU-driven scale step 215x161 -> 195x146; display=321x241, prior mean ms="
            << priorMean << '\n';
        capture("-dynamic-cut", frame);
        switched = true;
        break;
    }
    require(switched && priorMean > 0., "external SDK scale did not react to a completed GPU timing window");
    context.waitIdle();
    require(context.validationErrors() == 0, "Vulkan upscaler reported validation errors");
}

void verifyVulkanPipelineCache(VulkanRenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame) {
    const char* vertex = R"glsl(#version 420 core
layout(location = 0) in vec2 position;
void main() { gl_Position = vec4(position, 0, 1); }
)glsl";
    const char* firstFragment = R"glsl(#version 420 core
layout(location = 0) out vec4 color;
uniform float red;
void main() { color = vec4(red, 0, 0, 0.5); }
)glsl";
    const char* nextFragment = R"glsl(#version 420 core
layout(location = 0) out vec4 color;
uniform vec3 colorFactor;
void main() { color = vec4(colorFactor, 0.5); }
)glsl";
    auto shader = context.createShader("tests/vulkan-pipeline-cache");
    require(shader && shader->compileAndReplace(vertex, firstFragment), "PSO cache fixture could not compile its first program");
    const auto initialSignature = shader->programLayout()->signature;

    const float vertices[] = {-1.f, -1.f, 0.f, 0.f, 3.f, -1.f, 0.f, 0.f, -1.f, 3.f, 0.f, 0.f};
    GeometryDesc geometryDesc;
    geometryDesc.vertexCount = 3;
    geometryDesc.layout.strideBytes = 4 * sizeof(float);
    geometryDesc.layout.attributes = {{0, 2, 0}};
    const auto simple = context.createGeometry(geometryDesc, vertices);
    geometryDesc.layout.attributes.push_back({1, 2, 2 * sizeof(float)});
    const auto withUnusedInput = context.createGeometry(geometryDesc, vertices);
    RenderTargetDesc desc;
    desc.width = desc.height = 8;
    desc.debugName = "tests/vulkan-pipeline-cache";
    desc.colors.emplace_back();
    RenderTarget previous(context, desc);
    RenderTarget next(context, desc);
    RenderTarget blended(context, desc);
    auto depthDesc = desc;
    depthDesc.depth.enabled = true;
    RenderTarget withDepth(context, depthDesc);
    auto minMaxDesc = desc;
    minMaxDesc.colors.front().clearColor = glm::vec4(.125f, 0.f, 0.f, .25f);
    RenderTarget minMax(context, minMaxDesc);
    desc.colors.front().format = TextureFormat::RGBA16_Float;
    RenderTarget narrower(context, desc);
    require(simple && withUnusedInput && previous.isValid() && next.isValid() && blended.isValid() && narrower.isValid() &&
        withDepth.isValid() && minMax.isValid(),
        "PSO cache fixture resources could not be created");

    GraphicsPipeline pipeline;
    pipeline.shader = shader.get();
    pipeline.rasterizationState.cullMode = CullMode::None;
    DepthStencilState depth;
    depth.depthTest = depth.depthWrite = false;
    const auto draw = [&](RenderTarget& target, const Geometry& geometry) {
        require(context.beginRendering(target.framebuffer()), "PSO cache fixture could not begin its render pass");
        context.setDepthStencilState(depth);
        context.bindPipeline(pipeline);
        context.draw(geometry, 0, 3);
        context.endRendering();
    };

    const auto initial = context.graphicsPipelineCacheStats();
    beginFrame();
    shader->setFloat("red", .25f);
    draw(previous, *simple);
    auto& blends = pipeline.rasterizationState.blendState.attachmentsBlendState;
    blends.push_back({0, {}});
    blends.front().blendState.srcColor = BlendFactor::SrcAlpha;
    blends.push_back({4, BlendState(BlendFactor::One, BlendFactor::One, BlendFactor::One, BlendFactor::One)});
    depth.depthTest = depth.depthWrite = true;
    draw(previous, *withUnusedInput);
    const auto equivalent = context.graphicsPipelineCacheStats();
    require(equivalent.created == initial.created + 1 && equivalent.reused == initial.reused + 1,
        "unused blend, depth or vertex state caused a new graphics pipeline");

    depth.depthTest = depth.depthWrite = false;
    draw(withDepth, *simple);
    depth.depthWrite = true;
    draw(withDepth, *simple);
    const auto ignoredDepthWrite = context.graphicsPipelineCacheStats();
    require(ignoredDepthWrite.created == equivalent.created + 1 && ignoredDepthWrite.reused == equivalent.reused + 1,
        "depth writes with depth testing disabled split the cache");
    // 保留深度后以同一深度绘制。若先前曾写入，用 LESS 比较时这次绘制不会通过。
    withDepth.framebuffer().depthStencilAttachment.action = AttachmentAction::Load;
    depth.depthTest = true;
    depth.depthWrite = false;
    shader->setFloat("red", .625f);
    draw(withDepth, *simple);

    auto& blend = blends.front().blendState;
    blend = BlendState(BlendFactor::One, BlendFactor::One, BlendFactor::One, BlendFactor::One, BlendOp::Min, BlendOp::Max);
    shader->setFloat("red", .25f);
    const auto beforeMinMax = context.graphicsPipelineCacheStats();
    draw(minMax, *simple);
    blend.srcColor = blend.destColor = blend.srcAlpha = blend.destAlpha = BlendFactor::Zero;
    draw(minMax, *simple);
    const auto ignoredBlendFactors = context.graphicsPipelineCacheStats();
    require(ignoredBlendFactors.created == beforeMinMax.created + 1 && ignoredBlendFactors.reused == beforeMinMax.reused + 1,
        "MIN or MAX blend factors split the cache");
    blend = BlendState{};
    blend.srcColor = BlendFactor::SrcAlpha;

    // 首个命令缓冲区仍引用旧描述符和 PSO，重载发生在提交前。
    require(shader->compileAndReplace(vertex, nextFragment) && shader->programLayout()->signature != initialSignature,
        "PSO cache fixture did not publish its changed layout");
    shader->setVec3("colorFactor", {.75f, 0.f, 0.f});
    draw(next, *simple);
    shader->setVec3("colorFactor", {.625f, 0.f, 0.f});
    draw(narrower, *simple);
    shader->setVec3("colorFactor", {.5f, 0.f, 0.f});
    blends.front().blendState.enabled = true;
    draw(blended, *simple);
    endFrame();
    const auto replaced = context.graphicsPipelineCacheStats();
    require(replaced.created == ignoredBlendFactors.created + 3, "new layout, target format or blend did not recreate the pipeline");
    const auto minMaxPixel = context.readColorPixel(*minMax.colorTexture(), 4, 4);
    require(std::abs(context.readColorPixel(*withDepth.colorTexture(), 4, 4).r - .625f) < .001f &&
        std::abs(minMaxPixel.r - .125f) < .001f && std::abs(minMaxPixel.a - .5f) < .001f,
        "inert depth write or blend factors altered the readback");
    require(std::abs(context.readColorPixel(*previous.colorTexture(), 4, 4).r - .25f) < .001f &&
        std::abs(context.readColorPixel(*next.colorTexture(), 4, 4).r - .75f) < .001f &&
        std::abs(context.readColorPixel(*narrower.colorTexture(), 4, 4).r - .625f) < .001f &&
        std::abs(context.readColorPixel(*blended.colorTexture(), 4, 4).r - .25f) < .001f,
        "PSO or descriptor replacement changed old commands or new output");
    std::cout << "Vulkan PSO cache: retained old commands, per-draw uniform slices red 0.25 / 0.75 / 0.625 / 0.25\n";
    std::cout << "Vulkan PSO cache: reused inactive depth writes and MIN/MAX factors; depth witness 0.625, MIN/MAX 0.125/0.5\n";
}

void verifyVulkanDescriptorCache(VulkanRenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame) {
    const char* vertex = R"glsl(#version 420 core
layout(location = 0) in vec2 position;
void main() { gl_Position = vec4(position, 0, 1); }
)glsl";
    const char* fragment = R"glsl(#version 420 core
layout(location = 0) out vec4 color;
uniform sampler2D albedo;
layout(std140, binding = 1) uniform Draw { float contribution; };
layout(std140, binding = 2) uniform View { float scale; };
void main() { color = vec4(texture(albedo, vec2(0.5)).r * contribution * scale + (scale - 0.5), 0, 0, 1); }
)glsl";
    auto shader = context.createShader("tests/descriptor-cache");
    const auto quad = createFullscreenQuad(context);
    require(shader && shader->compileAndReplace(vertex, fragment) && quad, "descriptor cache fixture creation failed");
    TextureDesc texelDesc;
    texelDesc.width = texelDesc.height = 1;
    texelDesc.format = TextureFormat::RGBA32_Float;
    const glm::vec4 texelA(.5f, 0.f, 0.f, 1.f), texelB(.75f, 0.f, 0.f, 1.f);
    const TextureUpload2D uploadA{&texelA, sizeof(texelA)}, uploadB{&texelB, sizeof(texelB)};
    const auto textureA = context.createTexture2D(texelDesc, &uploadA);
    const auto textureB = context.createTexture2D(texelDesc, &uploadB);
    RenderTargetDesc desc;
    desc.debugName = "tests/descriptor-cache";
    desc.width = desc.height = 8;
    desc.colors.emplace_back().format = TextureFormat::RGBA32_Float;
    RenderTarget targetA(context, desc), targetReuse(context, desc), targetB(context, desc);
    RenderTarget targetReload(context, desc), targetNextFrame(context, desc);
    require(textureA && textureB && targetA.isValid() && targetReuse.isValid() && targetB.isValid() &&
        targetReload.isValid() && targetNextFrame.isValid(),
        "descriptor cache textures could not be created");

    const auto draw = [&](RenderTarget& target, const Texture2D& texture, float factor) {
        require(context.transitionTexture(texture, TextureAccess::ShaderSample, {}) &&
            context.beginRendering(target.framebuffer()), "descriptor cache render pass could not be started");
        context.setDepthStencilState({false, false});
        GraphicsPipeline pipeline;
        pipeline.shader = shader.get();
        pipeline.rasterizationState.cullMode = CullMode::None;
        context.bindPipeline(pipeline);
        context.bindTexture2D(2, &texture);
        shader->setInt("albedo", 2);
        shader->setFloat("contribution", factor * 2.f);
        shader->setFloat("scale", .5f);
        context.draw(*quad, 0, 6);
        context.endRendering();
    };

    const auto initial = context.graphicsDescriptorCacheStats();
    beginFrame();
    draw(targetA, *textureA, .5f);
    draw(targetReuse, *textureA, 1.f);
    draw(targetB, *textureB, 1.f);
    const auto cached = context.graphicsDescriptorCacheStats();
    require(cached.created == initial.created + 2 && cached.reused == initial.reused + 1,
        "descriptor cache did not reuse repeated textures or confused two materials");
    const auto oldLayout = shader->programLayout()->signature;
    std::string revised(fragment);
    revised.insert(revised.find("float contribution"), "vec4 padding; ");
    revised.replace(revised.find("* contribution"), std::string_view("* contribution").size(),
        "* (contribution + padding.x)");
    require(shader->compileAndReplace(vertex, revised.c_str()) && shader->programLayout()->signature != oldLayout,
        "descriptor cache fixture did not publish the changed layout");
    draw(targetReload, *textureA, .25f);
    endFrame();
    const auto reloaded = context.graphicsDescriptorCacheStats();
    require(reloaded.created == cached.created + 1 && reloaded.reused == cached.reused,
        "descriptor cache reused a set across a layout reload");
    beginFrame();
    draw(targetNextFrame, *textureA, .75f);
    endFrame();
    const auto next = context.graphicsDescriptorCacheStats();
    require(next.created == reloaded.created + 1 && next.reused == reloaded.reused,
        "descriptor cache reused a set from a prior pool reset");
    const auto red = [&](const RenderTarget& target) { return context.readColorPixel(*target.colorTexture(), 4, 4).r; };
    require(std::abs(red(targetA) - .25f) < .001f && std::abs(red(targetReuse) - .5f) < .001f &&
        std::abs(red(targetB) - .75f) < .001f && std::abs(red(targetReload) - .125f) < .001f &&
        std::abs(red(targetNextFrame) - .375f) < .001f,
        "descriptor reuse did not preserve each draw's sampled texture and dynamic offset");
    std::cout << "Vulkan descriptor cache: two textures, one reused set, layout reload and frame reset, red 0.25 / 0.5 / 0.75 / 0.125 / 0.375\n";
}

void verifyFrameGpuTiming(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const FrameCallback& finishImmediateCommands) {
    auto timer = context.createFrameGpuTimer();
    require(timer != nullptr && !timer->poll(), "GPU timer unavailable or returned an unwritten query");
    RenderTargetDesc desc;
    desc.debugName = "GPU timer fixture";
    desc.width = 128;
    desc.height = 64;
    desc.colors.emplace_back();
    RenderTarget target(context, desc);
    require(target.isValid(), "GPU timing fixture could not create its target");

    const auto record = [&](std::uint64_t tag, bool keep) {
        require(timer->begin(tag), "GPU timer did not acquire a free slot");
        require(!timer->begin(tag + 100), "GPU timer overwrote an active interval");
        require(context.beginRendering(target.framebuffer()), "GPU timing fixture could not begin rendering");
        context.endRendering();
        timer->end(keep);
    };
    const bool deferred = context.backend() == RenderBackend::Vulkan;
    const auto verify = [&](std::uint64_t tag) {
        const auto sample = timer->poll();
        require(sample && sample->tag == tag && std::isfinite(sample->milliseconds) && sample->milliseconds >= 0.0,
            "missing, reordered or invalid GPU timestamp result");
        std::cout << (deferred ? "Vulkan" : "OpenGL") << " GPU timing tag=" << tag << " ms=" << sample->milliseconds << '\n';
        return sample->milliseconds;
    };

    beginFrame();
    for (std::uint64_t tag : {41, 42, 43, 44}) record(tag, tag != 42);
    require(!timer->begin(45), "GPU timer did not skip while every slot was pending");
    if (deferred) require(!timer->poll(), "GPU timer read an unsubmitted Vulkan sample");
    endFrame();
    finishImmediateCommands();

    beginFrame();
    double totalMilliseconds = 0.0;
    for (std::uint64_t tag : {41, 43, 44}) totalMilliseconds += verify(tag);
    require(totalMilliseconds > 0.0 && !timer->poll(), "GPU timer repeated a sample or returned an empty interval sequence");
    record(51, true);
    if (deferred) require(!timer->poll(), "reused Vulkan query returned stale timestamps before submission");
    endFrame();
    finishImmediateCommands();

    beginFrame();
    verify(51);
    require(!timer->poll(), "reused timestamp slot returned a duplicate result");
    endFrame();
}

void verifyVulkanPassGpuTiming(VulkanRenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame) {
    // 基础时间戳测试可在只有图形能力的队列运行。只有独立阶段的重前序对照需要 Compute。
    if (!context.computeCapabilities()) {
        std::cout << "Vulkan isolated light pass comparison skipped: graphics queue has no compute support\n";
        return;
    }
    // 两个阶段互不访问对方的资源。较重的 Compute 从属于前序阶段，不能计到轻量清屏里。
    const char* source = R"GLSL(#version 430 core
layout(local_size_x = 64) in;
layout(std430, binding = 0) writeonly buffer OutputValues { uint values[]; } outputValues;
void main() {
    uint index = gl_GlobalInvocationID.x;
    uint value = index + 1u;
    for (uint step = 0u; step < 1024u + (index & 255u); ++step) {
        value ^= value << 13u;
        value ^= value >> 17u;
        value ^= value << 5u;
    }
    outputValues.values[index] = value;
}
)GLSL";
    constexpr std::uint32_t groups = 1024;
    constexpr BufferRange range{0, groups * 64 * sizeof(std::uint32_t)};
    const auto pipeline = context.createComputePipeline({"GPU timing predecessor", source, {{0, BufferAccess::StorageWrite}}});
    const auto buffer = context.createBuffer({range.byteSize, BufferUsage::Storage, BufferHostAccess::None, "GPU timing predecessor"});
    RenderTargetDesc desc;
    desc.debugName = "pass GPU timing fixture";
    desc.width = desc.height = 16;
    desc.colors.emplace_back();
    RenderTarget target(context, desc);
    auto passTimer = context.createPassGpuTimer();
    auto frameTimer = context.createFrameGpuTimer();
    auto wholeTimer = context.createFrameGpuTimer();
    require(pipeline && buffer && target.isValid() && passTimer && frameTimer && wholeTimer,
        "could not set up the isolated Vulkan timing fixture");
    const auto measure = [&](bool heavy, FrameGpuTimer& timer, std::uint64_t tag) {
        RenderGraph graph;
        if (heavy) {
            const auto predecessor = graph.importBuffer("heavy predecessor", *buffer, range, BufferAccess::StorageWrite, false);
            graph.addPass("heavy predecessor", {{predecessor, BufferAccess::StorageWrite, range}},
                [&, predecessor](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
                    return rhi->dispatch(*pipeline, {{0, inputs.buffer(predecessor, range), range}}, {groups, 1, 1})
                        ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
                }, RenderGraphPassPurpose::SideEffect);
        }
        const auto color = graph.importTexture("small clear", *target.colorTexture());
        graph.addPass("timed clear", {{color, TextureAccess::ColorAttachment}}, [&](RenderContext* rhi) {
            if (!rhi->beginRendering(target.framebuffer())) return RenderGraphPassResult::Failed;
            rhi->endRendering();
            return RenderGraphPassResult::Success;
        });
        graph.exportTexture("clear", {color});
        beginFrame();
        require(wholeTimer->begin(tag), "whole timing window could not begin");
        require(graph.executeForOutputs(&context, {{"timed clear", &timer, tag}}) && graph.wasWritten(color) &&
            graph.stats().failedPassCount == 0 && graph.stats().skippedPassCount == 0,
            "Vulkan timing graph did not execute both requested stages");
        wholeTimer->end(true);
        endFrame();
        context.waitIdle();
        const auto pass = timer.poll();
        const auto whole = wholeTimer->poll();
        require(pass && whole && pass->tag == tag && whole->tag == tag && std::isfinite(pass->milliseconds) &&
            std::isfinite(whole->milliseconds) && pass->milliseconds >= 0.0,
            "Vulkan isolated timing did not publish the expected tag");
        return std::pair{pass->milliseconds, whole->milliseconds};
    };
    measure(false, *passTimer, 81); // 预热同一个清屏目标。
    const auto [baseline, baselineWhole] = measure(false, *passTimer, 82);
    const auto [isolated, heavyWhole] = measure(true, *passTimer, 83);
    const auto [frameScoped, controlWhole] = measure(true, *frameTimer, 84);
    std::cout << "Vulkan isolated light pass ms, alone/after heavy/frame-style after heavy=" << baseline << '/' << isolated
        << '/' << frameScoped << ", whole windows=" << baselineWhole << '/' << heavyWhole << '/' << controlWhole << '\n';
    require(heavyWhole > baselineWhole * 4.0 && isolated < heavyWhole * .3 &&
        std::abs(isolated - baseline) < heavyWhole * .2, "Vulkan charged the heavy predecessor to the isolated light pass");
}

void verifyOpenGLFrameGpuTiming(OpenGLRenderContext& context, const FrameCallback& noop) {
    const bool hasQueryBuffer = GLAD_GL_VERSION_4_4 || glfwExtensionSupported("GL_ARB_query_buffer_object") ||
        glfwExtensionSupported("GL_AMD_query_buffer_object");
    GLuint hostBuffer = 0;
    GLint previousBuffer = 0;
    if (hasQueryBuffer) {
        glGetIntegerv(GL_QUERY_BUFFER_BINDING, &previousBuffer);
        glGenBuffers(1, &hostBuffer);
        glBindBuffer(GL_QUERY_BUFFER, hostBuffer);
        glBufferData(GL_QUERY_BUFFER, 64, nullptr, GL_STREAM_READ);
        require(hostBuffer != 0 && glGetError() == GL_NO_ERROR, "could not prepare host query buffer");
    }
    verifyFrameGpuTiming(context, noop, noop, [] { glFinish(); });
    if (hasQueryBuffer) {
        GLint preserved = 0;
        glGetIntegerv(GL_QUERY_BUFFER_BINDING, &preserved);
        glBindBuffer(GL_QUERY_BUFFER, static_cast<GLuint>(previousBuffer));
        glDeleteBuffers(1, &hostBuffer);
        require(static_cast<GLuint>(preserved) == hostBuffer && glGetError() == GL_NO_ERROR,
            "GPU timing changed the host query buffer or generated a GL error");
        std::cout << "OpenGL GPU timing preserved the host query buffer\n";
    }
}

void verifyDynamicResolutionRenderer(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const FrameCallback& finishImmediateCommands) {
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    auto input = display_tests::createEdgeScene(assets);
    input.historyKey = 1;
    const Camera camera({0, 0, 3});
    RenderFrameOptions options;
    options.renderScale = .67f;
    options.upscaler = UpscalerMode::Taau;
    options.display.enabled = options.exportSceneDepth = true;
    // 极低预算使定向测试能用真实 GPU 时间触发切档，无需对特定设备写死耗时预期。
    options.dynamicResolution = {true, .5f, .0001f};
    const auto draw = [&] {
        beginFrame();
        const auto f = renderer.renderFrame(input, camera, options);
        endFrame();
        finishImmediateCommands();
        require(f.color && f.sceneDepth && f.displayColor && f.appliedUpscaler == UpscalerMode::Taau &&
            f.displayExtent == glm::ivec2(97, 61) && f.displayColor->width() == 97 && f.displayColor->height() == 61 &&
            glm::ivec2(f.sceneDepth->width(), f.sceneDepth->height()) == f.sceneExtent,
            "dynamic scale changed the display or used a mismatched depth attachment");
        return f;
    };
    bool switched = false;
    double measured = 0.0;
    for (int i = 0; i < 48; ++i) {
        const auto f = draw();
        require(f.dynamicResolution.enabled && f.dynamicResolution.gpuTimingAvailable, "dynamic GPU timer unavailable");
        if (f.dynamicResolution.meanGpuMs) measured = *f.dynamicResolution.meanGpuMs;
        if (f.sceneExtent == glm::ivec2(65, 41)) continue;
        require(i >= 8 && f.sceneExtent == glm::ivec2(59, 37) && f.viewHistoryStatus == ViewHistoryStatus::TargetChanged &&
            !f.previousSceneHistory && f.temporalFeedback && f.temporalFeedback->width() == 97,
            "dynamic cut used stale history or did not take the first bounded step");
        std::cout << (context.backend() == RenderBackend::Vulkan ? "Vulkan" : "OpenGL") << " dynamic scale cut at frame " << i
            << ": 65x41 -> 59x37, display=97x61, prior mean GPU ms=" << measured << '\n';
        switched = true;
        break;
    }
    require(switched && measured > 0.0, "dynamic resolution never consumed a completed GPU timing window");
    options.dynamicResolution.enabled = false;
    const auto fixed = draw();
    require(!fixed.dynamicResolution.enabled && fixed.sceneExtent == glm::ivec2(65, 41) &&
        fixed.viewHistoryStatus == ViewHistoryStatus::TargetChanged, "turning off dynamic mode did not restore the requested fixed scale");
}

void verifyAaCombinations(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixel& readPixel) {
    AssetManager assets(context, ".");
    auto input = display_tests::createEdgeScene(assets);
    input.historyKey = 1;
    auto& instance = input.instances.front();
    instance.key = InstanceKey{1, 0};
    instance.previousWorldMatrix = instance.worldMatrix;
    const Camera camera(glm::vec3(0.f, 0.f, 3.f));
    const auto render = [&](Renderer& renderer, const RenderFrameOptions& options) {
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        endFrame();
        require(frame.color && frame.displayColor, "missing mixed AA frame outputs");
        return frame;
    };

    RenderFrameOptions taa;
    taa.display.enabled = true;
    taa.upscaler = UpscalerMode::NativeTaa;
    taa.sceneSamples = 4;
    taa.display.antiAliasing = DisplayAntiAliasing::FXAA;
    Renderer taaFxaa(context, assets);
    taaFxaa.resize(97, 61);
    const auto filtered = render(taaFxaa, taa);
    require(filtered.nativeTaaApplied && filtered.sceneSamples == 1 &&
        filtered.sceneSampleFallback == SceneSampleFallback::NativeTaa &&
        filtered.displayColor->desc().debugName.find("display/fxaa:") == 0,
        "TAA did not select 1x and allow FXAA on its display output");

    Renderer taaSmaa(context, assets);
    taaSmaa.resize(97, 61);
    taa.display.antiAliasing = DisplayAntiAliasing::SMAA;
    taa.display.smaaView = SmaaView::Edges;
    taa.effect = PostProcessEffect::Afterimage;
    taa.bloom.enabled = false;
    taa.temporalDebug = TemporalDebugView::Rejection;
    const auto diagnostic = render(taaSmaa, taa);
    // 首帧时域拒绝诊断为蓝色；边缘诊断在平坦背景上为黑色。
    require(diagnostic.nativeTaaApplied && glm::vec3(readPixel(*diagnostic.displayColor, 2, 2)) == glm::vec3(0, 0, 1),
        "SMAA diagnostics hid the active TAA diagnostic");
    taa.temporalDebug = TemporalDebugView::Off;
    taa.clearColor = glm::vec4(.35f, .07f, .1f, 1.f);
    const auto paired = render(taaSmaa, taa);
    const auto background = glm::vec3(readPixel(*paired.color, 2, 2));
    require(paired.nativeTaaApplied && glm::length(background - glm::vec3(taa.clearColor)) < .002f &&
        glm::vec3(readPixel(*paired.displayColor, 2, 2)) == glm::vec3(0.f),
        "Afterimage remained active with TAA or SMAA edge view did not return");
    taa.effect = PostProcessEffect::ShutterBlur;
    taa.time = 1.f / 60.f;
    const auto noShutter = render(taaSmaa, taa);
    require(noShutter.nativeTaaApplied && noShutter.color->desc().debugName.find("post.shutter:") != 0,
        "shutter ran on the TAA grid");

    Renderer spatial(context, assets);
    spatial.resize(97, 61);
    RenderFrameOptions shutter;
    shutter.display.enabled = true;
    shutter.display.antiAliasing = DisplayAntiAliasing::SMAA;
    shutter.display.smaaView = SmaaView::Edges;
    shutter.effect = PostProcessEffect::ShutterBlur;
    shutter.bloom.enabled = false;
    shutter.sceneSamples = 2;
    require(!render(spatial, shutter).sceneVelocity, "shutter first frame ran an unused velocity pass");
    shutter.time = 1.f / 60.f;
    const auto multisampled = render(spatial, shutter);
    require((context.backend() == RenderBackend::OpenGL ? multisampled.sceneSamples > 1 && multisampled.sceneDepthResolved :
        multisampled.sceneSamples == 1 && multisampled.sceneSampleFallback == SceneSampleFallback::ShutterBlur) &&
        multisampled.sceneVelocity && multisampled.hdrResourceName == "post.shutter",
        "MSAA preference suppressed rigid shutter blur");
    shutter.sceneSamples = 1;
    shutter.jitterPixels = glm::vec2(.25f, -.125f);
    shutter.time += 1.f / 60.f;
    const auto jittered = render(spatial, shutter);
    require(jittered.jitterPixels == shutter.jitterPixels && !jittered.sceneVelocity &&
        glm::vec3(readPixel(*jittered.displayColor, 2, 2)) == glm::vec3(0.f),
        "manual jitter blocked spatial AA or ran the shutter velocity pass");
    shutter.jitterPixels = glm::vec2(0.f);
    shutter.shutterBlur.shutterSeconds = 0.f;
    shutter.time += 1.f / 60.f;
    require(!render(spatial, shutter).sceneVelocity, "zero shutter ran a velocity pass");
    shutter.shutterBlur.shutterSeconds = ShutterBlurOptions{}.shutterSeconds;
    shutter.shutterBlur.maxRadiusPx = 0.f;
    shutter.time += 1.f / 60.f;
    require(!render(spatial, shutter).sceneVelocity, "zero radius ran a velocity pass");
    shutter.shutterBlur.maxRadiusPx = ShutterBlurOptions{}.maxRadiusPx;
    shutter.time += 1.f / 60.f;
    const auto resumed = render(spatial, shutter);
    require(resumed.sceneSamples == 1 && resumed.sceneVelocity &&
        resumed.color->desc().debugName.find("post.shutter:") == 0, "shutter did not resume on the 1x unjittered grid");
    std::cout << "AA combinations: TAA+FXAA and TAA+SMAA applied, spatial scene samples="
              << multisampled.sceneSamples << ", shutter resumed at 1x\n";

    Renderer automaticPoses(context, assets);
    automaticPoses.resize(97, 61);
    Scene scene("Shutter poses during bypass");
    ViewerTemporalDemo demo;
    require(demo.initialize(scene, assets), "missing automatic shutter pose fixture");
    demo.setTick(scene, 40);
    shutter.jitterPixels = glm::vec2(.25f, 0.f);
    beginFrame();
    const auto bypassed = automaticPoses.renderFrame(scene, camera, shutter);
    endFrame();
    require(bypassed.color && !bypassed.sceneVelocity, "bypassed Scene frame ran a velocity pass");
    demo.setTick(scene, 60);
    shutter.jitterPixels = glm::vec2(0.f);
    shutter.time += 1.f / 60.f;
    beginFrame();
    const auto moved = automaticPoses.renderFrame(scene, camera, shutter);
    endFrame();
    require(moved.sceneVelocity, "Scene did not resume shutter velocity");
    // 面板在 z=0.4 处平移 0.25 世界单位。相机固定，投影决定像素速度。
    const auto measured = sampleFrameTexture(context, assets, *moved.sceneVelocity, {39, 21}, beginFrame, endFrame, readPixel);
    const float expected = .25f * 30.5f / (2.6f * std::tan(glm::radians(camera.verticalFov() * .5f)));
    const auto velocity = glm::vec2(measured.foreground) * glm::vec2(97, 61);
    require(glm::length(velocity - glm::vec2(expected, 0.f)) < .02f, "shutter lost the Scene pose captured during bypass");
    std::cout << "Shutter Scene velocity after bypass=" << velocity.x << ',' << velocity.y << " px\n";
}

// 八相位预热后连续测四个周期。每列对应同一个稳定输出像素，不能先对区域取均值。
using WireSequence = std::array<std::array<float, 32>, 8>;

void checkWireSequence(const WireSequence& sequence, float scale, bool stop, bool filtered) {
    std::array<float, 8> mean{}, deviation{}, span{}, adjacent{};
    for (int p = 0; p < 8; ++p) {
        const auto& values = sequence[p];
        for (float value : values) {
            require(std::isfinite(value), "non-finite wire signal");
            mean[p] += value / values.size();
        }
        const auto bounds = std::minmax_element(values.begin(), values.end());
        span[p] = *bounds.second - *bounds.first;
        for (int i = 0; i < 32; ++i) {
            const float delta = values[i] - mean[p];
            deviation[p] += delta * delta / values.size();
            if (i) adjacent[p] += std::abs(values[i] - values[i - 1]) / (values.size() - 1);
        }
        deviation[p] = std::sqrt(deviation[p]);
    }
    std::cout << "Wire scale=" << scale << " stopped=" << stop << (filtered ? " HDR" : " current");
    const auto report = [](const char* name, std::array<float, 8> values) {
        const auto worst = std::max_element(values.begin(), values.end()) - values.begin();
        std::sort(values.begin(), values.end());
        std::cout << ' ' << name << " median=" << .5f * (values[3] + values[4])
            << " p90=" << values[6] + .3f * (values[7] - values[6]) << " max=" << values.back() << " x=" << 48 + worst;
        return values.back();
    };
    const float sigma = report("sigma", deviation);
    const float peak = report("span", span);
    const float mae = report("adjacent", adjacent);
    // 独立积分的两处亮线中心为 x=50、53，暗间隙为 48、51、54。
    const float contrast = std::min(mean[2], mean[5]) - std::max({mean[0], mean[3], mean[6]});
    float coverage = 0.f;
    for (float value : mean) coverage += value / mean.size();
    std::cout << " mean=" << coverage << " contrast=" << contrast << '\n';
    if (!filtered) {
        require(peak > 1.f, "wire control lost jitter contrast");
        return;
    }
    // 发布基线最差标准差、峰峰差和相邻帧 MAE 至少为 0.376、0.977、0.592。
    require(sigma < .15f && peak < .48f && mae < .2f, "stationary wire flicker");
    require(coverage > .28f && coverage < .45f && contrast > (scale == 1.f ? .5f : .32f),
        "wire coverage or contrast lost");
}

// 两块相接的共面表面在稳定网格 x=49 处分界，右侧只改自发光，保留几何和材质身份。
bool verifyLocalFlash(RenderContext& context, AssetManager& assets, Renderer& renderer,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel, float scale) {
    Camera camera(glm::vec3(0,0,3));
    Scene scene("Coplanar flash");
    for (float left : {-1.f, 0.f}) {
        require(addViewerBloomSample(scene, assets), "missing flash surface");
        auto& node = *scene.getRootChildren().back();
        node.getTransform().setLocalScale({1.f / .30f, 1.f / .34f, 1.f});
        node.getTransform().setLocalPosition({left + 3.f * std::tan(glm::radians(22.5f)) / 61.f - .38f / .30f, -.5f - .30f / .34f, 0.f});
        node.getMeshes().front()->effectiveMaterialAsset()->material.emissiveColor = glm::vec3(1.f);
    }
    auto& emission = scene.getRootChildren().back()->getMeshes().front()->effectiveMaterialAsset()->material.emissiveColor;
    RenderFrameOptions options;
    options.upscaler = scale == 1.f ? UpscalerMode::NativeTaa : UpscalerMode::Taau;
    options.exportColorClippedHistory = true;
    options.renderScale = scale;
    renderer.releaseViewHistory(options.viewId);
    int residual = 0;
    bool responsive = true;
    for (int tick = 0; tick < 24; ++tick) {
        emission = glm::vec3(tick >= 8 && tick < 16 ? 9.f : 1.f);
        beginFrame();
        const auto f = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(f.appliedUpscaler == options.upscaler && f.temporalFeedback && f.temporalResolvedHistory &&
            f.currentSceneHistory && (tick == 0 || f.colorClippedSceneHistory),
            "local flash lost reconstruction");
        if (tick < 8) continue;
        const auto at = [&](const Texture2D* t) { return readPixel(*t, 49, 30).r; };
        const float current = at(f.currentSceneHistory);
        const float resolved = at(f.temporalResolvedHistory);
        if (tick == 8 || tick == 16) {
            const auto weight = sampleFrameTexture(context, assets, *f.temporalFeedback, {49,30}, beginFrame, endFrame, readPixel).foreground.r;
            // 亮起时边缘的当前重建受双线性采样影响。熄灭后两侧均为 1，必须立即清除高亮。
            responsive &= weight < .6f && (tick == 8 ? current > 4.f && resolved > 3.f : current == 1.f);
            std::cout << "Local flash scale=" << scale << " tick=" << tick << " current=" << current
                << " clip=" << at(f.colorClippedSceneHistory) << " weight=" << weight << " resolved=" << resolved << '\n';
        }
        require(std::isfinite(resolved), "non-finite flash response");
        if (tick >= 16 && std::abs(resolved - 1.f) > .01f) ++residual;
    }
    std::cout << "Local flash residual frames=" << residual << '\n';
    return responsive && residual == 0;
}

enum class WireParity { All, NativeTaa, Taau };

void verifyWireStability(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixel& readPixel, const std::filesystem::path& directory, WireParity group = WireParity::All) {
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    Scene scene("Wire stability");
    ViewerTemporalDemo demo;
    require(demo.initialize(scene, assets), "missing static wires");
    std::vector<float> scales;
    if (group != WireParity::Taau) scales.push_back(1.f);
    if (group != WireParity::NativeTaa) scales.push_back(.67f);
    for (float scale : scales)
        require(verifyLocalFlash(context, assets, renderer, beginFrame, endFrame, readPixel, scale),
            "coplanar flash response lagged");
    std::ofstream trace;
    if (!directory.empty()) {
        std::filesystem::create_directories(directory);
        trace.open(directory / "wire.csv");
        require(trace.is_open(), "could not open wire trace");
        trace << "scale,stop,tick,x,u,v,jx,jy,status,vx,vy,valid,expected,depth,accepted,reproject,clip,weight,count,current,resolved,hdr\n";
    }
    for (float scale : scales) for (bool stop : {false, true}) {
        Camera camera(glm::vec3(0,0,3));
        RenderFrameOptions options;
        options.upscaler = scale == 1.f ? UpscalerMode::NativeTaa : UpscalerMode::Taau;
        options.exportColorClippedHistory = true;
        options.renderScale = scale;
        renderer.releaseViewHistory(options.viewId);
        WireSequence raw{}, output{};
        for (int tick = stop ? -8 : 0; tick < 40; ++tick) {
            if (tick <= 0) camera.setPosition({tick * .01f, 0, 3});
            beginFrame();
            const auto f = renderer.renderFrame(scene, camera, options);
            endFrame();
            require(f.appliedUpscaler == options.upscaler && f.temporalFeedback && f.currentSceneHistory &&
                f.temporalResolvedHistory && f.color, "missing wire history");
            if (tick < 8) continue;
            require(f.foregroundMotion && f.reprojectedSceneHistory && f.depthValidatedSceneHistory &&
                f.colorClippedSceneHistory, "wire history reset");
            for (int x = 48; x <= 55; ++x) {
                const auto at = [&](const Texture2D* texture) { return readPixel(*texture, x, 45); };
                const float current = at(f.currentSceneHistory).r;
                const float hdr = at(f.color).r;
                raw[x - 48][tick - 8] = current;
                output[x - 48][tick - 8] = hdr;
                if (trace.is_open()) {
                    const glm::vec2 uv = glm::vec2(x + .5f, 45.5f) / glm::vec2(f.displayExtent);
                    const auto raster = glm::ivec2(uv * glm::vec2(f.sceneExtent) + f.jitterPixels);
                    const auto m = readPixel(*f.foregroundMotion, raster.x, raster.y);
                    const auto r = at(f.reprojectedSceneHistory);
                    const auto state = sampleFrameTexture(context, assets, *f.temporalFeedback, {x,45}, beginFrame, endFrame, readPixel).foreground;
                    trace << scale << ',' << stop << ',' << tick << ',' << x << ',' << uv.x << ',' << uv.y << ','
                        << f.jitterPixels.x << ',' << f.jitterPixels.y << ',' << int(f.viewHistoryStatus) << ','
                        << m.x << ',' << m.y << ',' << (m.z > 0) << ',' << m.z << ',' << r.a << ','
                        << (at(f.depthValidatedSceneHistory).a > 0) << ',' << r.r << ',' << at(f.colorClippedSceneHistory).r
                        << ',' << state.r << ',' << state.g << ',' << current << ',' << at(f.temporalResolvedHistory).r << ',' << hdr << '\n';
                }
            }
        }
        checkWireSequence(raw, scale, stop, false);
        checkWireSequence(output, scale, stop, true);
    }
    if (trace.is_open()) require(bool(trace.flush()), "wire trace write failed");
}

void verifyTemporalQuality(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixel& readPixel, const std::filesystem::path& captureDirectory) {
    if (!captureDirectory.empty()) {
        std::filesystem::create_directories(captureDirectory);
        require(std::filesystem::is_empty(captureDirectory), "temporal capture directory must be empty");
    }
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    Camera camera(glm::vec3(0,0,3));
    Scene scene("Temporal quality");
    ViewerTemporalDemo demo;
    require(demo.initialize(scene, assets), "could not initialize temporal quality fixture");
    RenderFrameOptions options;
    options.upscaler = UpscalerMode::NativeTaa;
    options.viewId = {47, 1};
    const float focalPixels = 30.5f / std::tan(glm::radians(22.5f));
    // 独立在静态线条的平面上对每个像素积分。投影、线宽与自发光亮度均按夹具定义计算。
    const auto reference = [&](int pixelX) {
        int wireSamples = 0;
        constexpr int side = 32;
        for (int y = 0; y < side; ++y) for (int x = 0; x < side; ++x) {
            const float worldX = (pixelX + (x + .5f) / side - 48.5f) * 3.f / focalPixels;
            const float worldY = (45 + (y + .5f) / side - 30.5f) * 3.f / focalPixels;
            const float offset = std::fmod(worldX + 1.8f - .11f * (worldY - .12f) / .8f, .12f);
            if (offset < .018f) ++wireSamples;
        }
        return glm::mix(.125f, 2.f, static_cast<float>(wireSamples) / (side * side));
    };
    constexpr int probeCount = 8, measuredFrames = 16;
    std::array<float, probeCount> referenceColor{};
    for (int p = 0; p < probeCount; ++p) referenceColor[p] = reference(48 + p);
    std::array<double, 2> squaredError{}, lumaSum{}, lumaSquared{};
    bool occluderSeen = false, exposed = false;
    int ghostFrames = 0, exposedFrames = 0;
    for (int tick = 0; tick < 8 + measuredFrames; ++tick) {
        demo.setTick(scene, tick);
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.nativeTaaApplied && frame.currentSceneHistory && frame.temporalResolvedHistory, "missing temporal quality frame");
        const auto current = readPixel(*frame.currentSceneHistory, 20, 20);
        const float resolvedRed = readPixel(*frame.temporalResolvedHistory, 20, 20).r;
        require(std::isfinite(current.r) && std::isfinite(resolvedRed), "non-finite disocclusion luminance");
        const bool panelDepth = std::abs(current.a - 2.6f) < .003f;
        const bool boardDepth = std::abs(current.a - 3.f) < .004f;
        require(panelDepth || boardDepth, "disocclusion probe missed both scene surfaces");
        // 深度取最近光栅纹素。由探针像素中心减本帧抖动，反投到亮板平面，独立判断该 tick 的遮挡。
        const float panelX = (20.5f - 48.5f - frame.jitterPixels.x) * 2.6f / focalPixels - demo.movingX(tick);
        require(panelDepth == (panelX >= -.36f && panelX < -.13f), "disocclusion depth disagrees with panel trajectory");
        if (tick == 0) require(panelDepth && current.r > 2.f, "disocclusion probe did not start on the bright panel");
        writeSequenceFrame(captureDirectory, tick, *frame.temporalResolvedHistory, readPixel);
        if (panelDepth) {
            require(!exposed, "quality probe crossed back under the occluder");
            occluderSeen = true;
        } else if (occluderSeen) {
            exposed = true;
            ++exposedFrames;
            // 用同帧的稳定网格重建作对照，仅计入来自历史的额外亮度。
            if (resolvedRed - current.r > .05f) ++ghostFrames;
        }
        if (tick < 8) continue;
        const Texture2D* images[] = {frame.currentSceneHistory, frame.temporalResolvedHistory};
        // 以栅栏边沿内侧同一物点为基准，在稳定输出网格做横向双线性取样。夹具为灰度，R 即线性亮度。
        const float movingIndex = 48.f + (demo.movingX(tick) - .135f) * focalPixels / 2.6f;
        const int x = static_cast<int>(std::floor(movingIndex));
        for (int mode = 0; mode < 2; ++mode) {
            for (int p = 0; p < probeCount; ++p) {
                const double error = readPixel(*images[mode], 48 + p, 45).r - referenceColor[p];
                squaredError[mode] += error * error;
            }
            const double luminance = glm::mix(readPixel(*images[mode], x, 20).r, readPixel(*images[mode], x + 1, 20).r, movingIndex - x);
            lumaSum[mode] += luminance;
            lumaSquared[mode] += luminance * luminance;
        }
    }
    std::array<double, 2> variance{};
    for (int mode = 0; mode < 2; ++mode) {
        const double mean = lumaSum[mode] / measuredFrames;
        variance[mode] = lumaSquared[mode] / measuredFrames - mean * mean;
        std::cout << "Temporal sequence " << (mode ? "TAA" : "current") << " frames=" << measuredFrames
            << " staticRMSE=" << std::sqrt(squaredError[mode] / (probeCount * measuredFrames))
            << " compensatedLumaVariance=" << variance[mode] << '\n';
    }
    std::cout << "Temporal disocclusion exposedFrames=" << exposedFrames << " ghostFrames=" << ghostFrames << '\n';
    require(squaredError[1] < squaredError[0], "TAA did not improve static wire convergence");
    require(variance[0] > 0 && variance[1] >= 0 && variance[1] <= variance[0],
        "compensated moving-edge variance increased");
    require(exposed && exposedFrames >= 4 && ghostFrames == 0, "temporal disocclusion regression");
    camera.setPosition({.35f, 0, 3});
    options.resetMotionHistory = true;
    demo.setTick(scene, 24);
    beginFrame();
    const auto cut = renderer.renderFrame(scene, camera, options);
    endFrame();
    require(cut.nativeTaaApplied && cut.currentSceneHistory && cut.temporalResolvedHistory &&
        cut.viewHistoryStatus == ViewHistoryStatus::ExplicitReset && !cut.previousSampling, "sequence cut retained previous metadata");
    for (const auto pixel : {glm::ivec2{20,20}, {48,45}, {52,45}, {35,18}, {60,30}}) {
        require(readPixel(*cut.temporalResolvedHistory, pixel.x, pixel.y) == readPixel(*cut.currentSceneHistory, pixel.x, pixel.y),
            "sequence cut retained previous color");
    }
    writeSequenceFrame(captureDirectory, 24, *cut.temporalResolvedHistory, readPixel);
    // 提交后立刻释放，不在中间做同步读回。下一帧的 fence 回收旧目标，同一视口从首帧开始。
    options.resetMotionHistory = false;
    beginFrame();
    const auto inFlight = renderer.renderFrame(scene, camera, options);
    endFrame();
    require(inFlight.nativeTaaApplied && inFlight.previousSampling, "missing temporal frame before release");
    renderer.releaseViewHistory(options.viewId);
    beginFrame();
    const auto restarted = renderer.renderFrame(scene, camera, options);
    endFrame();
    require(restarted.nativeTaaApplied && restarted.viewHistoryStatus == ViewHistoryStatus::FirstFrame && !restarted.previousSampling,
        "released temporal slot did not restart");
}

void verifyTemporalPlayback(AssetManager& assets, Renderer& renderer, Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    Scene scene("Temporal playback");
    ViewerTemporalDemo demo;
    require(demo.initialize(scene, assets), "could not initialize playback fixture");
    RenderFrameOptions options;
    options.upscaler = UpscalerMode::NativeTaa;
    options.viewId = {46, 1};
    ViewerTemporalInput input;
    const auto submit = [&](bool pause, bool step, bool rewind, unsigned tick, ViewHistoryStatus status, bool accept = true) {
        options.resetMotionHistory = input.update({pause, step, rewind, false}, demo, scene, camera, accept);
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(demo.tick() == tick && frame.nativeTaaApplied && frame.viewHistoryStatus == status, "wrong playback tick or reset state");
        if (status != ViewHistoryStatus::Continuous) {
            require(!frame.previousSampling && readPixel(*frame.temporalResolvedHistory, 20, 20) ==
                readPixel(*frame.currentSceneHistory, 20, 20), "playback discontinuity retained previous color");
        }
    };
    submit(false, false, false, 0, ViewHistoryStatus::FirstFrame);
    submit(false, false, false, 1, ViewHistoryStatus::Continuous);
    submit(true, false, false, 1, ViewHistoryStatus::ExplicitReset);
    submit(true, false, false, 1, ViewHistoryStatus::Continuous, false);
    submit(true, false, false, 1, ViewHistoryStatus::Continuous);
    submit(false, true, false, 1, ViewHistoryStatus::Continuous, false);
    submit(false, true, false, 1, ViewHistoryStatus::Continuous);
    submit(false, false, false, 1, ViewHistoryStatus::Continuous);
    submit(false, true, false, 2, ViewHistoryStatus::ExplicitReset);
    submit(false, true, false, 2, ViewHistoryStatus::Continuous);
    submit(false, false, true, 0, ViewHistoryStatus::ExplicitReset);
    submit(false, false, true, 0, ViewHistoryStatus::Continuous);
    submit(true, false, false, 0, ViewHistoryStatus::ExplicitReset);
    submit(false, false, false, 1, ViewHistoryStatus::Continuous);
    renderer.releaseViewHistory(options.viewId);
}

void verifyTemporalDebugViews(AssetManager& assets, Renderer& renderer, Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    Scene scene("Temporal debug views");
    require(addViewerBloomSample(scene, assets), "missing diagnostics geometry");
    RenderFrameOptions options;
    options.upscaler = UpscalerMode::NativeTaa;
    options.display.enabled = true;
    options.display.exposure = 1.f;
    const auto draw = [&](TemporalDebugView view, float gray) {
        options.temporalDebug = view;
        scene.getRootChildren().front()->getMeshes().front()->effectiveMaterialAsset()->material.emissiveColor = glm::vec3(gray);
        beginFrame();
        const auto f = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(f.nativeTaaApplied && f.displayColor, "debug view lost temporal HDR or display");
        return f;
    };
    const auto color = [&](const RenderedFrame& f) { return glm::vec3(readPixel(*f.displayColor, 61, 42)); };
    require(color(draw(TemporalDebugView::Rejection, 2)) == glm::vec3(0,0,1), "first-frame rejection legend is wrong");
    const auto prior = draw(TemporalDebugView::Reprojection, 8);
    require(glm::length(color(prior) - glm::vec3(1.f - std::exp(-2.f))) < .002f &&
        std::abs(readPixel(*prior.color, 61, 42).r - 8.f) < .001f, "reprojected view changed scene output or showed current color");
    const auto difference = draw(TemporalDebugView::ClipDifference, 1);
    require(glm::length(color(difference) - glm::vec3(7.f / 8.f)) < .002f, "clip difference did not compare validated and clipped HDR");
    require(glm::length(color(draw(TemporalDebugView::Weight, 1)) - glm::vec3(.75f)) < .002f, "weight debug reset or misread the recursive state");
    const auto accepted = draw(TemporalDebugView::Rejection, 1);
    require(color(accepted) == glm::vec3(0,1,0) && glm::vec3(readPixel(*accepted.displayColor, 0, 0)) == glm::vec3(0),
        "rejection view confused accepted and background pixels");
    const auto jitter = draw(TemporalDebugView::Jitter, 3);
    const float raster = readPixel(*jitter.displayColor, 64, 42).r;
    require(std::abs(raster - (1.f - std::exp(-3.f))) < .002f, "jitter view did not display the raw raster");
}

void verifyNativeTaa(AssetManager& assets, Renderer& renderer, Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    Scene scene("Native TAA");
    require(addViewerBloomSample(scene, assets), "missing TAA geometry");
    auto& emitter = scene.getRootChildren().front()->getMeshes().front()->effectiveMaterialAsset()->material;
    emitter.emissiveColor = glm::vec3(2.f);
    RenderFrameOptions options;
    options.viewId = {27, 1};
    options.sceneSamples = 4;
    options.display.enabled = true;
    options.display.exposure = .75f;
    options.clearColor = {0, 0, 0, .375f};
    const auto draw = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && frame.displayColor, "missing native TAA frame");
        return frame;
    };
    const auto spatial = draw();
    require(!spatial.nativeTaaApplied, "TAA ran before selection");
    options.upscaler = UpscalerMode::NativeTaa;
    options.exportColorClippedHistory = true;
    const auto first = draw();
    require(first.nativeTaaApplied && first.sceneSamples == 1 && first.sceneSampleFallback == SceneSampleFallback::NativeTaa &&
        first.viewHistoryStatus == ViewHistoryStatus::ReconstructionChanged && !first.previousStableView &&
        first.jitterPixels != glm::vec2(0) && first.temporalResolvedHistory && first.foregroundMotion,
        "native TAA did not select its single-sample jittered input");
    const float seed = readPixel(*first.temporalResolvedHistory, 64, 42).r;
    require(std::abs(readPixel(*first.currentSceneHistory, 64, 42).r - seed) < .001f &&
        std::abs(readPixel(*first.color, 64, 42).r - seed) < .001f &&
        std::abs(readPixel(*first.color, 0, 0).a - .375f) < .001f, "TAA seed did not preserve current reconstruction or alpha");
    options.bloom.enabled = true;
    options.bloom.source = BloomSource::SceneHighlights;
    options.bloom.highlights.threshold = 100.f;
    options.bloom.highlights.knee = 0.f;
    emitter.emissiveColor = glm::vec3(8.f);
    options.display.exposure = .5f;
    const auto second = draw();
    require(second.nativeTaaApplied && second.colorClippedSceneHistory && second.jitterPixels != first.jitterPixels &&
        second.previousSampling && second.previousSampling->jitterPixels == first.jitterPixels &&
        second.previousSampling->extent == glm::ivec2(97, 61) && second.previousSampling->displayExposure == .75f,
        "native TAA did not use continuous foreground history");
    const float filtered = readPixel(*second.temporalResolvedHistory, 64, 42).r;
    const float rawStable = readPixel(*second.currentSceneHistory, 64, 42).r;
    std::cout << "Native TAA current/resolved/Bloom/display=" << rawStable << '/' << filtered << '/'
        << readPixel(*second.color, 64, 42).r << '/' << readPixel(*second.displayColor, 64, 42).r << '\n';
    require(std::abs(filtered - rawStable) > .01f && std::abs(readPixel(*second.color, 64, 42).r - filtered) < .003f &&
        std::abs(readPixel(*second.displayColor, 64, 42).r - (1.f - std::exp(-filtered * .5f))) < .002f,
        "Bloom or tone mapping bypassed temporal reconstruction");
    options.resetMotionHistory = true;
    const auto cut = draw();
    require(cut.nativeTaaApplied && !cut.previousStableView && !cut.previousSampling && cut.jitterPixels == first.jitterPixels &&
        readPixel(*cut.currentSceneHistory, 64, 42) == readPixel(*cut.temporalResolvedHistory, 64, 42), "native cut reused stale samples");
    options.upscaler = UpscalerMode::Spatial;
    options.exportColorClippedHistory = false;
    options.resetMotionHistory = false;
    const auto restored = draw();
    require(!restored.nativeTaaApplied && restored.sceneSamples == spatial.sceneSamples && restored.jitterPixels == glm::vec2(0),
        "disabling native TAA did not restore the requested scene sampling");
    std::cout << "Native TAA stable/resolved=" << rawStable << '/' << filtered << " restored samples=" << restored.sceneSamples << '\n';
}

void verifyTemporalFeedback(RenderContext& context, AssetManager& assets, Renderer& renderer, Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    Scene scene("Temporal feedback");
    require(addViewerBloomSample(scene, assets), "missing temporal feedback geometry");
    auto* node = scene.getRootChildren().front().get();
    auto& material = node->getMeshes().front()->effectiveMaterialAsset()->material;
    RenderFrameOptions options;
    options.exportTemporalResolve = true;
    const auto draw = [&](float gray) {
        material.emissiveColor = glm::vec3(gray);
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && frame.currentSceneHistory && frame.temporalResolvedHistory && frame.temporalFeedback,
            "missing temporal resolve or feedback state");
        return frame;
    };
    const auto stateAt = [&](const RenderedFrame& frame, int x) {
        return glm::vec2(sampleFrameTexture(context, assets, *frame.temporalFeedback, {x, 42}, beginFrame, endFrame, readPixel).foreground);
    };
    const auto first = draw(1.f);
    require(stateAt(first, 64) == glm::vec2(0, 1) &&
        readPixel(*first.temporalResolvedHistory, 64, 42) == readPixel(*first.currentSceneHistory, 64, 42), "temporal seed was not purely current");
    const auto two = draw(2.f);
    const float prior = readPixel(*two.temporalResolvedHistory, 64, 42).r;
    // 边缘邻域含背景零，前色 1 在当前范围 [0,2] 内；反馈为 (1/2)/(1+1/2)。
    require(std::abs(prior - 5.f / 3.f) < .001f && glm::length(stateAt(two, 64) - glm::vec2(1.f / 3.f, 2)) < .001f,
        "second frame has incorrect luminance feedback");
    options.viewId = {2, 1};
    require(stateAt(draw(7.f), 64) == glm::vec2(0, 1), "another viewport inherited temporal feedback");
    options.viewId = {};
    const auto three = draw(4.f);
    const float weight = (2.f / 3.f) / (1.f + (4.f - prior) / 4.f);
    const float recursive = readPixel(*three.temporalResolvedHistory, 64, 42).r;
    require(three.reprojectedSceneHistory && std::abs(readPixel(*three.reprojectedSceneHistory, 64, 42).r - prior) < .001f &&
        std::abs(recursive - glm::mix(4.f, prior, weight)) < .001f &&
        glm::length(stateAt(three, 64) - glm::vec2(weight, 3)) < .001f, "feedback used the previous raw frame instead of the accumulated color");
    auto& materialShader = node->getMeshes().front()->effectiveMaterialAsset()->shader;
    const auto originalShader = materialShader;
    materialShader = ShaderHandle("tests/velocity-only");
    assets.getShaderLibrary().registerPass(materialShader.name, ShaderPassType::Forward,
        {"resources/shaders/default_lit.vert", "resources/shaders/default_lit.frag", "", true});
    beginFrame();
    const auto legacy = renderer.renderFrame(scene, camera, options);
    endFrame();
    require(legacy.reprojectedSceneHistory && !legacy.temporalResolvedHistory && !legacy.temporalFeedback &&
        std::abs(readPixel(*legacy.reprojectedSceneHistory, 64, 42).r - 4.f) < .001f,
        "velocity-only material did not reproject the prior raw frame");
    materialShader = originalShader;
    require(stateAt(draw(4.f), 64) == glm::vec2(0, 1) && stateAt(draw(4.f), 64) == glm::vec2(.5f, 2),
        "temporal history did not restart after the velocity-only material");
    for (int i = 0; i < 5; ++i) draw(4.f);
    require(glm::length(stateAt(draw(4.f), 61) - glm::vec2(.875f, 8.f)) < .001f, "stationary feedback did not saturate at eight samples");
    const float unitsPerPixel = 6.f * std::tan(glm::radians(22.5f)) / 61.f;
    node->getTransform().setLocalPosition({8 * unitsPerPixel, 0, 0});
    const auto moving = draw(4.f);
    require(glm::length(stateAt(moving, 69) - glm::vec2(.4375f, 8.f)) < .001f, "eight-pixel motion did not reduce feedback");
    node->markMotionDiscontinuity();
    require(stateAt(draw(4.f), 69) == glm::vec2(0, 1), "rejected history retained feedback");
    options.resetMotionHistory = true;
    const auto cut = draw(9.f);
    require(!cut.reprojectedSceneHistory && stateAt(cut, 69) == glm::vec2(0, 1) &&
        readPixel(*cut.temporalResolvedHistory, 69, 42) == readPixel(*cut.currentSceneHistory, 69, 42), "cut did not seed current reconstruction");
    std::cout << "Temporal feedback second/third HDR=" << prior << '/' << recursive << " third weight=" << weight << '\n';
}

void verifyCameraReprojection(RenderContext& context, AssetManager& assets, Renderer& renderer, Scene& scene, Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    RenderFrameOptions options;
    options.exportSceneDepth = true;
    options.resetMotionHistory = true;
    options.jitterPixels = {.45f, -.35f};
    beginFrame();
    const auto first = renderer.renderFrame(scene, camera, options);
    endFrame();
    require(first.sceneDepth && !first.previousStableView && first.viewHistoryStatus == ViewHistoryStatus::ExplicitReset,
        "camera cut did not report an explicit reset");

    // 相机离 z=0 平面 3 个世界单位，视场角 45 度。相机向右下各移一像素，静止表面向左上移动。
    const auto initialPosition = camera.position();
    const float worldUnitsPerPixel = 6.f * std::tan(glm::radians(22.5f)) / 61.f;
    camera.setPosition(initialPosition + glm::vec3(worldUnitsPerPixel, -worldUnitsPerPixel, 0));
    options.resetMotionHistory = false;
    options.jitterPixels = {-.25f, .5f};
    beginFrame();
    const auto frame = renderer.renderFrame(scene, camera, options);
    endFrame();
    camera.setPosition(initialPosition);
    require(frame.sceneDepth && frame.previousStableView && frame.previousStableView->viewProjection() == first.view.viewProjection(),
        "camera reprojection missing the previous stable view");
    const glm::ivec2 pixel(61, 42);
    const auto samples = sampleSceneDepth(context, assets, *frame.sceneDepth, pixel, beginFrame, endFrame, readPixel);
    const auto world = frame.worldPositionFromDepth(pixel, samples.foreground);
    require(world.has_value(), "missing static surface for camera reprojection");
    const auto currentClip = frame.view.viewProjection() * glm::vec4(*world, 1);
    const auto previousClip = frame.previousStableView->viewProjection() * glm::vec4(*world, 1);
    const auto displacement = .5f * glm::vec2(97, 61) *
        (glm::vec2(currentClip) / currentClip.w - glm::vec2(previousClip) / previousClip.w);
    std::cout << "Stable camera displacement pixels=(" << displacement.x << ',' << displacement.y << ")\n";
    require(glm::length(displacement - glm::vec2(-1, 1)) < .0001f, "incorrect stable camera displacement");
}

void verifyHaltonJitter(RenderContext& context, AssetManager& assets, Renderer& renderer, Scene& scene, Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    RenderFrameOptions options;
    options.viewId = {27, 1};
    options.useHaltonJitter = true;
    options.exportSceneVelocity = true;
    options.jitterPixels = {-.49f, .49f};
    const auto draw = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && frame.sceneVelocity && frame.sceneVelocityValidity, "missing jitter sequence output");
        return frame;
    };
    const auto radicalInverse = [](unsigned index, unsigned base) {
        double value = 0, place = 1.0 / base;
        while (index) {
            value += (index % base) * place;
            index /= base;
            place /= base;
        }
        return value;
    };
    glm::vec2 sum(0), start(0);
    unsigned rightCovered = 0, topCovered = 0;
    for (unsigned i = 1; i <= 8; ++i) {
        const auto frame = draw();
        const glm::vec2 expected(radicalInverse(i, 2) - 57.0 / 128.0, radicalInverse(i, 3) - .5);
        require(glm::length(frame.jitterPixels - expected) < 1e-6f &&
            frame.view.viewProjection() == camera.getView(97.f / 61.f).viewProjection(), "incorrect Halton phase or stable camera");
        const auto samples = sampleFrameTexture(context, assets, *frame.sceneVelocity, {61, 42}, beginFrame, endFrame, readPixel);
        require(glm::length(glm::vec2(samples.foreground)) < 1e-6f &&
            readPixel(*frame.sceneVelocityValidity, 61, 42).r == float(i != 1), "jitter leaked into stable scene velocity");
        rightCovered += readPixel(*frame.color, 65, 42).r > 4.f;
        topCovered += readPixel(*frame.color, 61, 46).r > 4.f;
        sum += frame.jitterPixels;
        if (i == 1) start = frame.jitterPixels;
        if (i == 4) {
            options.viewId.slot++;
            require(draw().jitterPixels == start, "another viewport consumed the active jitter phase");
            options.viewId.slot--;
        }
    }
    // 该四边形右边和上边分别约在 65.19、46.21；八个位置中各只有一次越过相应像素中心。
    require(glm::length(sum) < 1e-6f && rightCovered == 1 && topCovered == 1 && draw().jitterPixels == start,
        "Halton cycle changed its mean, coverage or wrap");
    options.resetMotionHistory = true;
    require(draw().jitterPixels == start, "camera cut did not restart the jitter sequence");
    options.resetMotionHistory = false;
    options.useHaltonJitter = false;
    require(draw().jitterPixels == options.jitterPixels, "manual jitter did not resume");
    options.useHaltonJitter = true;
    require(draw().jitterPixels == start, "re-enabled jitter did not restart");
    std::cout << "Halton 8 jitter sum=(" << sum.x << ',' << sum.y << ") right/top covered=" << rightCovered << '/' << topCovered << '\n';
}

void verifyProjectionJitter(Renderer& renderer, Scene& scene, Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    // 在 97×61 的目标上，发光体右上角投影到约 (65.19, 46.21)。
    const glm::vec2 extent(97, 61);
    const auto stable = camera.getView(extent.x / extent.y);
    RenderFrameOptions options;
    const auto capture = [&](glm::vec2 requested, glm::vec2 expected) {
        options.jitterPixels = requested;
        beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && frame.jitterPixels == expected && frame.view.cameraId == stable.cameraId &&
            frame.view.viewProjection() == stable.viewProjection(), "jitter changed the stable camera or reported offset");
        glm::vec3 origin, direction, stableOrigin, stableDirection;
        require(frame.view.screenRay({65.5f, 18.5f}, extent, origin, direction) &&
            stable.screenRay({65.5f, 18.5f}, extent, stableOrigin, stableDirection) &&
            origin == stableOrigin && direction == stableDirection, "projection jitter moved the picking ray");
        return glm::vec2(readPixel(*frame.color, 65, 42).r, readPixel(*frame.color, 61, 46).r);
    };
    const auto base = capture({0, 0}, {0, 0});
    const auto shifted = capture({.45f, .35f}, {.45f, .35f});
    // 沿 X 正向移动 0.25 像素后，右边缘仍在 x=65.5 左侧。若误用高度归一化 X，右边缘就会越过该点。
    const auto belowRightEdge = capture({.25f, .35f}, {.25f, .35f});
    const auto horizontal = capture({2.f, std::numeric_limits<float>::infinity()}, {.5f, 0.f});
    std::cout << "Projection jitter edge HDR red: base=" << base.x << ',' << base.y
              << " shifted=" << shifted.x << ',' << shifted.y << " belowRightEdge=" << belowRightEdge.x << ',' << belowRightEdge.y
              << " horizontal=" << horizontal.x << ',' << horizontal.y << '\n';
    require(glm::length(base) < .001f && glm::length(shifted - glm::vec2(8.f)) < .001f &&
        glm::length(belowRightEdge - glm::vec2(0, 8)) < .001f &&
        glm::length(horizontal - glm::vec2(8, 0)) < .001f, "incorrect per-axis raster displacement");
}

void verifySceneVelocityHistory(RenderContext& context, AssetManager& assets, Renderer& renderer, Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    Scene scene("Scene velocity history");
    require(addViewerBloomSample(scene, assets), "missing surface for scene velocity");
    RenderFrameOptions options;
    options.exportSceneVelocity = true;
    const auto draw = [&] {
        beginFrame();
        auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color, "missing scene history frame");
        return frame;
    };
    const glm::ivec2 probe(61, 42);
    const auto check = [&](glm::vec2 expectedPixels, bool valid) {
        const auto frame = draw();
        require(frame.sceneVelocity && frame.sceneVelocityValidity, "missing scene velocity");
        const auto samples = sampleFrameTexture(context, assets, *frame.sceneVelocity, probe, beginFrame, endFrame, readPixel);
        const glm::vec2 measured = glm::vec2(samples.foreground) * glm::vec2(97, 61);
        require(glm::length(measured - expectedPixels) < .002f && readPixel(*frame.sceneVelocityValidity, probe.x, probe.y).r == float(valid),
            "Scene velocity did not match the submitted instance history");
        std::cout << "Scene instance velocity pixels=(" << measured.x << ',' << measured.y << ") valid=" << valid << '\n';
    };

    check({0, 0}, false);
    auto* node = scene.getMeshNodes().front();
    const float worldUnitsPerPixel = 6.f * std::tan(glm::radians(22.5f)) / 61.f;
    node->getTransform().setLocalPosition({worldUnitsPerPixel, -worldUnitsPerPixel, 0});
    check({1, -1}, true);
    check({0, 0}, true);
    // 两个视口以不同姿态起步，回看同一个新姿态应各自只沿一条轴移动一像素。
    options.viewId = {1, 1};
    node->getTransform().setLocalPosition({0, 0, 0});
    check({0, 0}, false);
    node->getTransform().setLocalPosition({worldUnitsPerPixel, 0, 0});
    options.viewId = {};
    check({0, 1}, true);
    options.viewId = {1, 1};
    check({1, 0}, true);
    options.exportSceneVelocity = false;
    require(!draw().sceneVelocity, "disabled Scene velocity returned an attachment");
    options.exportSceneVelocity = true;
    check({0, 0}, false);
    check({0, 0}, true);

    // 用几何相同的独立资源替换原槽，像素保持可见，但无法沿用旧表面的前一姿态。
    AssetManager otherAssets(context, ".");
    Scene other("Replacement surface");
    require(addViewerBloomSample(other, otherAssets), "could not create independent geometry");
    auto& slot = *node->getMeshes().front();
    const auto replacement = other.getMeshNodes().front()->getMeshes().front()->geometryAsset();
    require(slot.gpuResource() != replacement->resource.get(), "fixture reused the same geometry");
    slot.source = replacement;
    check({0, 0}, false);
    check({0, 0}, true);
    scene.detach(node).reset();
    require(addViewerBloomSample(scene, otherAssets), "could not recreate surface");
    check({0, 0}, false);
    check({0, 0}, true);

    beginFrame();
    const auto direct = renderer.renderFrame(extractRenderFrameInput(scene), camera, options);
    endFrame();
    require(direct.sceneVelocityValidity && direct.viewHistoryStatus == ViewHistoryStatus::InputChanged &&
        readPixel(*direct.sceneVelocityValidity, probe.x, probe.y).r == 0.f,
        "direct submission inherited a Scene pose");
    check({0, 0}, false);
}

void verifySubtreeTeleport(RenderContext& context, AssetManager& assets, Renderer& renderer, Camera& camera,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel) {
    Scene scene("Subtree teleport");
    const auto addSurface = [&] {
        require(addViewerBloomSample(scene, assets), "could not add teleport surface");
        return scene.getRootChildren().back().get();
    };
    auto* parent = addSurface();
    auto* child = addSurface();
    auto* sibling = addSurface();
    require(scene.reparent(child, parent), "could not attach teleport child");
    const float pixelSize = 6.f * std::tan(glm::radians(22.5f)) / 61.f;
    child->getTransform().setLocalPosition({-12 * pixelSize, 0, 0});
    sibling->getTransform().setLocalPosition({-25 * pixelSize, 0, 0});
    RenderFrameOptions options;
    options.exportSceneVelocity = true;
    const auto draw = [&] {
        beginFrame();
        auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.sceneVelocity && frame.sceneVelocityValidity, "teleport frame missing velocity");
        return frame;
    };
    const auto validity = [&](const RenderedFrame& frame) {
        // 从右到左依次是父、子、兄弟；移动一像素后探针仍在各自的四边形内。
        return glm::vec3(readPixel(*frame.sceneVelocityValidity, 61, 42).r,
            readPixel(*frame.sceneVelocityValidity, 49, 42).r, readPixel(*frame.sceneVelocityValidity, 36, 42).r);
    };
    require(validity(draw()) == glm::vec3(0) && validity(draw()) == glm::vec3(1), "teleport fixture did not establish history");
    const auto previous = extractRenderFrameInput(scene);
    parent->getTransform().setLocalPosition({pixelSize, 0, 0});
    parent->markMotionDiscontinuity();
    sibling->getTransform().setLocalPosition({-24 * pixelSize, 0, 0});
    const auto jumped = draw();
    require(validity(jumped) == glm::vec3(0, 0, 1), "teleport invalidated the wrong instances");
    const auto marked = sampleFrameTexture(context, assets, *jumped.sceneVelocity, {49, 42}, beginFrame, endFrame, readPixel);
    const auto peer = sampleFrameTexture(context, assets, *jumped.sceneVelocity, {36, 42}, beginFrame, endFrame, readPixel);
    const float peerPixels = peer.foreground.r * 97.f;
    require(glm::vec2(marked.foreground) == glm::vec2(0) && std::abs(peerPixels - 1.f) < .002f,
        "subtree teleport lost independent sibling motion");
    std::cout << "Teleport validity parent/child/sibling=0/0/1, sibling horizontal pixels=" << peerPixels << '\n';
    const auto current = extractRenderFrameInput(scene, previous);
    require(current.instances.size() == 3, "extraction lost a teleport instance");
    for (const auto& instance : current.instances) {
        require(instance.previousWorldMatrix.has_value() == (instance.key->node == sibling->getId()),
            "Scene submission consumed the discontinuity for an independent snapshot");
    }
    require(validity(draw()) == glm::vec3(1), "subtree history did not resume after teleport");
    const auto next = extractRenderFrameInput(scene, current);
    for (const auto& instance : next.instances) require(instance.previousWorldMatrix.has_value(), "snapshot history did not resume");
}

enum class RectangularParity { All, Projection, Temporal };

void verifyRectangularBloom(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixel& readPixel, RectangularParity group) {
    constexpr int width = 97, height = 61;
    context.windowsWidth = width;
    context.windowsHeight = height;
    AssetManager assets(context, ".");
    Scene scene("Rectangular Bloom baseline");
    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    if (group != RectangularParity::Temporal) {
        RenderFrameOptions options;
        options.display.enabled = true;
        options.display.exposure = 1.f;
        options.clearColor = glm::vec4(.03f, .07f, .11f, 1.f);
        // 按附件坐标依次采样亮核、四边形右侧和上方紧邻处，以及对角。
        const std::array<glm::ivec2, 4> probes{{{61, 42}, {66, 42}, {61, 48}, {0, 0}}};
        const auto captureHdr = [&](bool bloom) {
            options.bloom.enabled = bloom;
            beginFrame();
            const auto frame = renderer.renderFrame(scene, camera, options);
            require(frame.color && frame.displayColor && frame.color->width() == width && frame.color->height() == height &&
                frame.displayColor->width() == width && frame.displayColor->height() == height, "incorrect rectangular frame size");
            require(!bloom || frame.color->desc().debugName == "post/bloom:color0", "rectangular Bloom fell back");
            endFrame();
            std::array<glm::vec3, 4> hdr;
            for (std::size_t i = 0; i < probes.size(); ++i) {
                hdr[i] = glm::vec3(readPixel(*frame.color, probes[i].x, probes[i].y));
            }
            return hdr;
        };
        for (const auto& pixel : captureHdr(true)) {
            require(glm::length(pixel - glm::vec3(options.clearColor)) < .001f, "Bloom changed flat scene HDR");
        }

        require(addViewerBloomSample(scene, assets), "Viewer Bloom sample unavailable");
        const auto baseline = captureHdr(false);
        const auto bloom = captureHdr(true);
        // 垂直视场角为 45 度时，四边形覆盖 x=58..64、y=38..45，含两端。
        // 对红色通道亮值为 8 的二值遮罩，在纹素中心进行边缘钳制的双线性采样。
        // 四点下采样和五点上采样得到下列线性 HDR 增量。
        // 若两轴都用宽度的倒数计算偏移，四边形上方的增量会从 0.5111 变为 0.2944。
        const std::array<float, 4> expectedRedHalo{{2.0325f, .5902f, .5111f, .0148f}};
        for (std::size_t i = 0; i < probes.size(); ++i) {
            const float expectedBase = i == 0 ? 8.f : options.clearColor.r;
            const float redHalo = bloom[i].r - baseline[i].r;
            std::cout << "rectangular red HDR (" << probes[i].x << ", " << probes[i].y << ") off=" << baseline[i].r
                << " on=" << bloom[i].r << " delta=" << redHalo << '\n';
            require(std::abs(baseline[i].r - expectedBase) < .001f, "misplaced Viewer Bloom sample");
            // 沿用光晕测试的容差，以容纳 GPU 插值的舍入误差。
            require(std::abs(redHalo - expectedRedHalo[i]) < .003f, "misplaced rectangular Bloom response");
        }
        verifyPixelRadial(renderer, scene, camera, options, beginFrame, endFrame, readPixel);
        verifyProjectionJitter(renderer, scene, camera, beginFrame, endFrame, readPixel);
        verifyHaltonJitter(context, assets, renderer, scene, camera, beginFrame, endFrame, readPixel);
        verifyDepthReconstruction(context, assets, renderer, scene, camera, beginFrame, endFrame, readPixel);
        verifyCameraReprojection(context, assets, renderer, scene, camera, beginFrame, endFrame, readPixel);
        verifySceneHistoryCapture(renderer, scene, camera, beginFrame, endFrame, readPixel);
        verifyReprojectedHistory(context, assets, renderer, camera, beginFrame, endFrame, readPixel);
        verifyHistoryDepthTest(assets, renderer, beginFrame, endFrame, readPixel);
        verifyHistoryColorClip(assets, renderer, camera, beginFrame, endFrame, readPixel);
    } else {
        require(addViewerBloomSample(scene, assets), "Viewer Bloom sample unavailable");
    }
    if (group == RectangularParity::Projection) return;

    verifyTemporalFeedback(context, assets, renderer, camera, beginFrame, endFrame, readPixel);
    verifyForegroundMotion(context, assets, renderer, beginFrame, endFrame, readPixel);
    verifyNativeTaa(assets, renderer, camera, beginFrame, endFrame, readPixel);
    verifyNativeEdgeMotion(context, assets, renderer, camera, beginFrame, endFrame, readPixel);
    verifyNativeMaskAlignment(context, assets, camera, beginFrame, endFrame, readPixel);
    verifyTemporalDebugViews(assets, renderer, camera, beginFrame, endFrame, readPixel);
    verifyTemporalPlayback(assets, renderer, camera, beginFrame, endFrame, readPixel);
    verifyTemporalReactivity(context, assets, renderer, camera, beginFrame, endFrame, readPixel);
    verifySceneVelocityHistory(context, assets, renderer, camera, beginFrame, endFrame, readPixel);
    verifySubtreeTeleport(context, assets, renderer, camera, beginFrame, endFrame, readPixel);
    verifyPixelRipple(renderer, scene, camera, beginFrame, endFrame, readPixel);
    verifyTinyBloom(renderer, scene, beginFrame, endFrame, readPixel);
    verifySceneHighlights(renderer, scene, beginFrame, endFrame, readPixel);
}

void verifyBloomHalo(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixel& readPixel) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    auto input = display_tests::createEdgeScene(assets);
    require(input.instances.front().meshResource != nullptr, "backend could not upload the Bloom fixture");
    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.display.enabled = true;
    constexpr std::size_t probeCount = 9;
    using BloomSamples = std::array<float, probeCount>;
    const std::array<glm::ivec2, probeCount> probes{{{7, 20}, {8, 24}, {8, 32}, {9, 38}, {10, 42},
        {41, 24}, {43, 32}, {46, 42}, {14, 24}}};
    RenderGraph::Stats beforeRadial;
    const auto capture = [&] {
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        require(frame.color && frame.displayColor && frame.sceneSamples == options.sceneSamples,
            "Bloom fixture did not produce the requested HDR and display frame");
        if (options.effect == PostProcessEffect::Afterimage) {
            require(frame.color->desc().debugName.find("post/motion-") == 0,
                "Bloom fixture fell back instead of running Afterimage");
        }
        if (options.effect == PostProcessEffect::RadialBlur) {
            // 从池中取得的纹理可能仍保留上一次分配时的调试名称。
            const auto& stats = renderer.getLastRenderGraphStats();
            require(stats.passCount == beforeRadial.passCount + 1 &&
                stats.skippedPassCount == beforeRadial.skippedPassCount && stats.failedPassCount == beforeRadial.failedPassCount,
                "Bloom fixture fell back instead of running Radial Blur");
        }
        endFrame();
        BloomSamples samples{};
        for (std::size_t i = 0; i < samples.size(); ++i) {
            samples[i] = readPixel(*frame.color, probes[i].x, probes[i].y).r;
        }
        return samples;
    };
    for (const auto samples : {1u, 2u, 4u}) {
        if (samples > 1) {
            const auto support = querySceneAttachmentSupport(context, samples);
            if (!support.hdrColor || !support.depthStencil) continue;
        }
        options.sceneSamples = samples;
        options.bloom.enabled = false;
        options.bloom.intensity = 1.0f;
        const auto baseline = capture();
        const auto baselinePasses = renderer.getLastRenderGraphStats().passCount;
        if (baseline.back() <= 2.9f) {
            std::cerr << "Bloom fixture, " << samples << "x, red probes:";
            for (const auto value : baseline) std::cerr << ' ' << value;
            std::cerr << '\n';
            throw std::runtime_error("Bloom fixture did not cover its interior probe");
        }
        options.bloom.enabled = true;
        const auto normal = capture();
        options.bloom.intensity = 2.0f;
        const auto strong = capture();
        unsigned int haloProbes = 0;
        for (std::size_t i = 0; i < baseline.size(); ++i) {
            const float contribution = normal[i] - baseline[i];
            if (baseline[i] < .001f && contribution > .01f) ++haloProbes;
            require(std::abs(strong[i] - baseline[i] - 2.0f * contribution) < .003f,
                "Bloom intensity did not scale the added light");
        }
        require(haloProbes >= 3, "Bloom did not extend beyond the geometry silhouette");
        options.bloom.intensity = 0.0f;
        const auto zero = capture();
        require(renderer.getLastRenderGraphStats().passCount == baselinePasses && zero == baseline,
            "zero Bloom intensity scheduled work or changed HDR");
    }

    options.sceneSamples = 1;
    options.bloom.intensity = 1.0f;
    const auto withBloomOnly = capture();
    beforeRadial = renderer.getLastRenderGraphStats();
    options.effect = PostProcessEffect::RadialBlur;
    const auto withRadial = capture();
    constexpr std::size_t dark = 1; // 在 64×64 的测试场景中，(8, 24) 位于自发光三角形之外。
    // 使用原有的泛光与径向模糊滤波核时，两个后端在此处读出的线性 HDR 红色分量均为 2.41155。
    require(std::abs(withRadial[dark] - 2.41155f) < .003f, "default Radial response changed at the legacy HDR probe");
    require(withRadial.back() + .003f >= 0.5f * withBloomOnly.back(),
        "Radial Blur clipped the HDR core below its center tap's contribution");
    options.radialBlur = {{0.5f, 0.5f}, 0.3f};
    require(capture() == withRadial, "default Radial settings differ from the legacy preset");
    options.radialBlur.pixelFilter.enabled = true;
    const auto pixelEquivalent = capture();
    for (std::size_t i = 0; i < probes.size(); ++i) {
        require(std::abs(pixelEquivalent[i] - withRadial[i]) < .003f, "unrestricted ten-tap pixel filter differs from legacy");
    }
    options.radialBlur.pixelFilter.enabled = false;

    options.bloom.enabled = false;
    options.effect = PostProcessEffect::None;
    const auto raw = capture();
    beforeRadial = renderer.getLastRenderGraphStats();
    options.effect = PostProcessEffect::RadialBlur;
    options.radialBlur.strength = 0.0f;
    const auto zeroStrength = capture();
    for (std::size_t i = 0; i < raw.size(); ++i) {
        require(std::abs(zeroStrength[i] - raw[i]) < .003f, "zero Radial strength changed linear HDR");
    }

    // 暗处采样点与发光区域内部位于同一行。强度最大时，最后一次采样到达中心。
    const auto pixelCenterUV = [](glm::ivec2 pixel) { return (glm::vec2(pixel) + 0.5f) / float(extent); };
    options.radialBlur.strength = 1.0f;
    options.radialBlur.centerUV = pixelCenterUV(probes[dark]);
    const auto centeredOnDark = capture();
    options.radialBlur.centerUV = pixelCenterUV(probes.back());
    const auto centeredOnLight = capture();
    options.radialBlur.centerUV.y = 1.0f;
    const auto centeredAbove = capture();
    // 本用例中，一次非中心采样对 HDR 红色分量的贡献为 0.05 × 3。
    require(std::abs(centeredOnDark[dark] - raw[dark]) < .003f &&
        centeredOnLight[dark] > centeredOnDark[dark] + .1f &&
        centeredAbove.back() < centeredOnLight.back() - .1f, "Radial center did not steer both sampling axes");
    std::cout << "Radial red HDR (" << probes[dark].x << ',' << probes[dark].y << ") defaultWithBloom="
              << withRadial[dark] << " noBloomZero=" << zeroStrength[dark] << " centeredOnDark=" << centeredOnDark[dark]
              << " centeredOnLight=" << centeredOnLight[dark] << " interiorCenterRaised=" << centeredAbove.back() << '\n';

    // 在 64×64 的附件上，采样点 (8, 24) 距 (14, 24) 恰好六个纹素。
    // 将硬边界半径向内缩一个纹素，结果应直接切换为十次采样全部生效的值。
    options.radialBlur.centerUV = pixelCenterUV(probes.back());
    auto& filter = options.radialBlur.pixelFilter;
    filter.enabled = true;
    filter.innerRadiusPx = filter.outerRadiusPx = 6.0f;
    const float atBoundary = capture()[dark];
    filter.innerRadiusPx = filter.outerRadiusPx = 5.0f;
    const float onePixelOutside = capture()[dark];
    std::cout << "pixel radial hard radius: source=" << raw[dark] << " atBoundary=" << atBoundary
              << " onePixelOutside=" << onePixelOutside << " unrestricted=" << centeredOnLight[dark] << '\n';
    require(atBoundary == raw[dark], "pixel radial blurred the inclusive hard boundary");
    require(std::abs(onePixelOutside - centeredOnLight[dark]) < .003f,
        "pixel radial did not reach full response one texel outside the hard boundary");

    options.radialBlur = {{0.5f, 1.0f}, 0.3f};
    const auto normalized = capture();
    options.radialBlur = {{std::numeric_limits<float>::quiet_NaN(), 2.0f}, std::numeric_limits<float>::infinity()};
    require(capture() == normalized, "Radial settings did not clamp or restore invalid components independently");
    options.bloom.enabled = true;
    input.historyKey = 1;
    options.effect = PostProcessEffect::Afterimage;
    for (int frame = 0; frame < 2; ++frame) {
        const auto afterMotion = capture();
        for (std::size_t i = 0; i < withBloomOnly.size(); ++i) {
            require(std::abs(afterMotion[i] - withBloomOnly[i]) < .003f,
                "Afterimage changed a stationary emissive core or its Bloom halo");
        }
    }
    options.effect = PostProcessEffect::None;

    auto litMaterial = std::make_shared<MaterialAsset>(*input.instances.front().materialAsset);
    litMaterial->material.emissiveColor = glm::vec3(0.0f);
    litMaterial->material.diffuseColor = glm::vec3(1.0f);
    input.instances.front().materialAsset = litMaterial;
    DirectionLight sun(glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(1.0f), 20.0f);
    input.directionalLight = &sun;
    options.sceneSamples = 1;
    options.bloom.enabled = false;
    options.bloom.intensity = 1.0f;
    const auto brightlyLit = capture();
    require(brightlyLit.back() > 1.0f, "non-emissive Bloom fixture was not bright enough");
    options.bloom.enabled = true;
    const auto withBloom = capture();
    for (std::size_t i = 0; i < brightlyLit.size(); ++i) {
        require(std::abs(withBloom[i] - brightlyLit[i]) < .001f, "direct lighting leaked into the emissive Bloom mask");
    }
}

struct SampleWindow {
    int warmupFrames;
    int measuredFrames;
};

void verifyOpenGLComputeLimits(const RenderDeviceInfo& info) {
    const bool hasCompute = info.apiMajor > 4 || (info.apiMajor == 4 && info.apiMinor >= 3) ||
        glfwExtensionSupported("GL_ARB_compute_shader");
    require(info.computeWorkGroups.has_value() == hasCompute, "GL compute limit availability differs from GLFW");
    if (!hasCompute) return;

    const auto& limits = *info.computeWorkGroups;
    for (GLuint axis = 0; axis < 3; ++axis) {
        GLint64 count = 0, size = 0;
        glGetInteger64i_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, axis, &count);
        glGetInteger64i_v(GL_MAX_COMPUTE_WORK_GROUP_SIZE, axis, &size);
        require(count == limits.maxGroupCount[axis] && size == limits.maxGroupSize[axis],
            "GL reported different work group dimensions from the native context");
    }
    GLint64 invocations = 0;
    glGetInteger64v(GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, &invocations);
    require(invocations == limits.maxInvocationsPerGroup, "GL reported an incorrect work group invocation limit");
}

void reportAaDevice(const char* backend, const std::optional<RenderDeviceInfo>& info) {
    require(info && !info->deviceName.empty() && info->apiMajor != 0 && !info->driverDescription.empty(),
        "backend did not report the AA measurement device");
    // 本用例以 1280×720 渲染，同时写入场景 HDR 颜色和自发光遮罩。
    require(info->maxTexture2DDimension >= 1280 && info->maxSimultaneousColorOutputs >= 2,
        "reported device limits cannot cover the AA fixture");
    std::cout << "AA device " << backend << " name=\"" << info->deviceName << "\" reportedApi="
        << info->apiMajor << '.' << info->apiMinor << " driver=\"" << info->driverDescription << "\""
        << " maxTexture2DDimension=" << info->maxTexture2DDimension
        << " maxSimultaneousColorOutputs=" << info->maxSimultaneousColorOutputs << '\n';
    std::cout << "Compute limits " << backend;
    if (info->computeWorkGroups) {
        const auto& limits = *info->computeWorkGroups;
        const auto& count = limits.maxGroupCount;
        const auto& size = limits.maxGroupSize;
        require(count[0] && count[1] && count[2] && size[0] && size[1] && size[2] && limits.maxInvocationsPerGroup,
            "reported compute limits contain zero");
        std::cout << " maxGroupCount=" << count[0] << 'x' << count[1] << 'x' << count[2]
            << " maxGroupSize=" << size[0] << 'x' << size[1] << 'x' << size[2]
            << " maxInvocationsPerGroup=" << limits.maxInvocationsPerGroup << '\n';
    } else {
        std::cout << " unavailable\n";
    }
}

struct BenchmarkCase {
    std::string name;
    RenderFrameOptions options;
    const char* expectedHdr = nullptr;
};

struct BenchmarkSuite {
    const char* name;
    std::vector<BenchmarkCase> cases;
    bool reportBloomStorage = false;
    bool temporalPlayback = false;
};

std::optional<BenchmarkSuite> selectBenchmark(const std::string& option) {
    RenderFrameOptions options;
    options.display.enabled = true;
    if (option == "--measure-taa") {
        options.bloom.enabled = false;
        BenchmarkSuite suite{"TAA", {{"off", options}}, false, true};
        options.upscaler = UpscalerMode::NativeTaa;
        options.exportColorClippedHistory = true;
        suite.cases.push_back({"native", options});
        return suite;
    }
    if (option == "--measure-aa" || option == "--measure-aa-stable") {
        std::vector<BenchmarkCase> cases{{"1x", options}};
        options.display.antiAliasing = DisplayAntiAliasing::FXAA;
        cases.push_back({"FXAA", options});
        options.display.antiAliasing = DisplayAntiAliasing::None;
        options.sceneSamples = 2;
        cases.push_back({"2x", options});
        options.sceneSamples = 4;
        cases.push_back({"4x", options});
        return BenchmarkSuite{"AA", std::move(cases)};
    }
    if (option == "--measure-bloom") {
        BenchmarkSuite suite{"Bloom", {}, true};
        options.bloom.intensity = 1.0f;
        for (auto samples : {1u, 2u, 4u}) {
            options.sceneSamples = samples;
            const auto prefix = std::to_string(samples) + "x-";
            options.bloom.enabled = false;
            suite.cases.push_back({prefix + "off", options, "scene/hdr:color0"});
            options.bloom.enabled = true;
            suite.cases.push_back({prefix + "on", options, "post/bloom:color0"});
        }
        return suite;
    }
    if (option != "--measure-radial") return std::nullopt;

    options.bloom.enabled = false;
    std::vector<BenchmarkCase> cases{{"off", options, "scene/hdr:color0"}};
    options.effect = PostProcessEffect::RadialBlur;
    cases.push_back({"legacy10", options, "post.radial:color0"});
    options.radialBlur.pixelFilter.enabled = true;
    for (auto taps : {RadialSampleCount::Four, RadialSampleCount::Ten, RadialSampleCount::Sixteen}) {
        options.radialBlur.pixelFilter.samples = taps;
        cases.push_back({"pixel" + std::to_string(static_cast<int>(taps)), options, "post.radial:color0"});
    }
    return BenchmarkSuite{"Radial", std::move(cases)};
}

void measureFrames(const char* backend, const BenchmarkSuite& suite, SampleWindow window, RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const std::function<bool()>& beginTiming, const FrameCallback& endTiming,
    const std::function<bool(double&)>& elapsedMilliseconds) {
    constexpr int width = 1280, height = 720;
    context.windowsWidth = width;
    context.windowsHeight = height;
    AssetManager assets(context, ".");
    RenderFrameInput input;
    std::optional<Scene> scene;
    ViewerTemporalDemo demo;
    if (suite.temporalPlayback) {
        scene.emplace("TAA timing");
        require(demo.initialize(*scene, assets), "missing temporal benchmark fixture");
    } else {
        input = display_tests::createEdgeScene(assets);
    }
    Camera camera(glm::vec3(0, 0, 3));
    for (const auto& mode : suite.cases) {
        Renderer renderer(context, assets);
        std::vector<double> times;
        RenderedFrame frame;
        std::uint32_t effectiveSamples = 0;
        bool effectiveFxaa = false;
        for (int i = 0; i < window.warmupFrames + window.measuredFrames; ++i) {
            if (scene) demo.setTick(*scene, i);
            beginFrame();
            const bool measuring = i >= window.warmupFrames;
            const bool timing = measuring && beginTiming();
            frame = scene ? renderer.renderFrame(*scene, camera, mode.options) : renderer.renderFrame(input, camera, mode.options);
            if (timing) endTiming();
            endFrame();
            require(frame.color && frame.displayColor, "benchmark frame is missing");
            if (scene) require(frame.nativeTaaApplied == (mode.options.upscaler == UpscalerMode::NativeTaa) &&
                (mode.options.upscaler != UpscalerMode::NativeTaa || (frame.temporalFeedback && (!i || frame.colorClippedSceneHistory))),
                "temporal benchmark fell back or lost recursive history");
            if (mode.expectedHdr) {
                // 每个用例都使用新资源池和固定的渲染阶段，因此首次分配的资源名称稳定。
                require(frame.color->desc().debugName == mode.expectedHdr && validAttachmentSamples(frame.sceneSamples) &&
                    frame.sceneSamples <= mode.options.sceneSamples &&
                    frame.displayColor->desc().debugName == "display/tone-map:color0",
                    "benchmark did not produce its expected HDR and display outputs");
            }
            if (!measuring) continue;
            const bool hasFxaa = frame.displayColor->desc().debugName == "display/fxaa:color0";
            require(!effectiveSamples || (frame.sceneSamples == effectiveSamples && hasFxaa == effectiveFxaa),
                "benchmark mode changed within the measurement window");
            effectiveSamples = frame.sceneSamples;
            effectiveFxaa = hasFxaa;
            if (timing) {
                double elapsed = 0.0;
                require(elapsedMilliseconds(elapsed) && std::isfinite(elapsed) && elapsed >= 0.0,
                    "benchmark GPU query returned an invalid time");
                times.push_back(elapsed);
            }
        }
        std::sort(times.begin(), times.end());
        std::cout << suite.name << " GPU " << backend << " " << width << "x" << height << " requested=" << mode.name
                  << " actual=" << frame.sceneSamples << "x sceneBytes=" << frame.sceneAttachmentBytes
                  << " displayPoolBytes=" << renderer.getRenderTargetPoolStats().estimatedBytes
                  << " peakLeasedPoolBytes=" << renderer.getRenderTargetPoolStats().peakEstimatedInUseBytes
                  << " sceneSampleFallback=\"" << sceneSampleFallbackText(frame.sceneSampleFallback) << "\""
                  << " actualFxaa=" << (effectiveFxaa ? "on" : "off") << " warmup=" << window.warmupFrames
                  << " samples=" << times.size() << "/" << window.measuredFrames;
        if (suite.reportBloomStorage) {
            // 即使关闭泛光，旧用例在单采样下仍保留两个 RGBA32F 附件和一个 D24S8 附件。
            constexpr std::size_t maskBytes = std::size_t(width) * height * 16;
            constexpr std::size_t resolvedBytes = 2 * maskBytes + std::size_t(width) * height * 4;
            const auto msaaBytes = frame.sceneSamples > 1 ? resolvedBytes * frame.sceneSamples : 0;
            require(frame.sceneAttachmentBytes == resolvedBytes + msaaBytes, "legacy Bloom scene layout changed");
            std::cout << " resolvedMaskBytes=" << maskBytes << " extraMsaaBytes=" << msaaBytes;
        }
        if (times.size() == static_cast<std::size_t>(window.measuredFrames)) {
            // 采用最近秩法，取累计样本比例首次达到或超过目标比例时的样本。
            const auto percentile = [&](std::size_t percent) {
                return times[(percent * times.size() + 99) / 100 - 1];
            };
            const auto middle = times.size() / 2;
            const double median = (times[(times.size() - 1) / 2] + times[middle]) * 0.5;
            std::cout << " medianMs=" << median << " p50Ms=" << percentile(50) << " p95Ms=" << percentile(95);
        } else {
            std::cout << " GPU timer unavailable";
        }
        constexpr char buildConfig[] = AA_BUILD_CONFIG;
        std::cout << " buildConfig=\"" << (buildConfig[0] ? buildConfig : "unspecified") << "\"\n";
    }
}

void verifyRgb565Presentation(OpenGLRenderContext& context) {
    constexpr int side = 32;
    const glm::vec3 chosenLevels(31.f, 63.f, 31.f);
    const glm::vec3 lowerCodes(8.f, 12.f, 17.f);
    const glm::vec3 encoded = (lowerCodes + .1f) / chosenLevels;
    const glm::vec4 linear(glm::pow((encoded + .055f) / 1.055f, glm::vec3(2.4f)), 1.f);
    TextureDesc inputDesc;
    inputDesc.width = inputDesc.height = 1;
    inputDesc.format = TextureFormat::RGBA32_Float;
    const TextureUpload2D upload{&linear, sizeof(linear)};
    const auto input = context.createTexture(inputDesc, &upload);
    AssetManager assets(context, ".");
    const auto shader = assets.getShaderLibrary().getPassStrict(
        ShaderHandle(ShaderLibrary::ScreenShaderName()), ShaderPassType::Forward);
    const auto quad = createFullscreenQuad(context);
    require(input && shader && quad, "could not prepare RGB565 presentation source");

    struct Target {
        GLuint fbo = 0;
        GLuint color = 0;
        ~Target() { glDeleteFramebuffers(1, &fbo); glDeleteRenderbuffers(1, &color); }
    } target;
    glGenFramebuffers(1, &target.fbo);
    glGenRenderbuffers(1, &target.color);
    glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);
    glBindRenderbuffer(GL_RENDERBUFFER, target.color);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGB565, side, side);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, target.color);
    require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "RGB565 attachment was not available");
    const auto levels = openGLColorQuantizationLevels(GL_COLOR_ATTACHMENT0);
    require(levels == chosenLevels, "OpenGL did not report the per-channel RGB565 levels");
    const bool previousDither = glIsEnabled(GL_DITHER);
    GLint viewport[4]{};
    glGetIntegerv(GL_VIEWPORT, viewport);
    glViewport(0, 0, side, side);
    const bool previousScissor = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_DITHER);
    {
        const ScopedOpenGLShaderDither scoped(true);
        require(!glIsEnabled(GL_DITHER), "native dithering was not suppressed while presenting");
        GraphicsPipeline pipeline;
        pipeline.shader = shader.get();
        pipeline.rasterizationState.cullMode = CullMode::None;
        context.bindPipeline(pipeline);
        shader->setInt("screenTexture", 0);
        shader->setVec3("outputQuantizationLevels", levels);
        shader->setInt("ditherSeed", 13);
        context.setDepthStencilState({false, false});
        context.bindTexture2D(0, input.get());
        context.draw(*quad, 0, 6);
    }
    require(glIsEnabled(GL_DITHER), "native dithering was not restored before the next draw");
    glDisable(GL_DITHER);
    { const ScopedOpenGLShaderDither scoped(true); }
    require(!glIsEnabled(GL_DITHER), "a previously disabled native dither was unexpectedly enabled");
    if (previousDither) glEnable(GL_DITHER);

    std::array<glm::vec3, side * side> pixels{};
    glReadPixels(0, 0, side, side, GL_RGB, GL_FLOAT, pixels.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    if (previousScissor) glEnable(GL_SCISSOR_TEST);
    require(context.checkErrors("RGB565 presentation"), "RGB565 test produced an OpenGL error");
    std::array<unsigned, 3> upper{};
    for (const auto& pixel : pixels) {
        for (int channel = 0; channel < 3; ++channel) {
            const auto code = std::lround(pixel[channel] * levels[channel]);
            const auto lower = std::lround(lowerCodes[channel]);
            if (code != lower && code != lower + 1) {
                std::cerr << "RGB565 unexpected channel " << channel << " code=" << code
                    << " normalized=" << pixel[channel] << " expected=" << lower << '/' << (lower + 1) << '\n';
                require(false, "RGB565 shader exceeded the neighboring code for a channel");
            }
            if (code == lower + 1) ++upper[channel];
        }
    }
    for (const auto count : upper) require(count > 0 && count < pixels.size(), "RGB565 shader did not use both adjacent codes");
    std::cout << "OpenGL RGB565 levels " << levels.r << '/' << levels.g << '/' << levels.b
        << ", upper counts " << upper[0] << '/' << upper[1] << '/' << upper[2] << " of " << pixels.size() << '\n';
}

void verifyPresentationEncoding(RenderContext& context,
    const FrameCallback& beginFrame, const FrameCallback& endFrame, const ReadPixel& readPixel,
    const std::function<void(bool)>& setFramebufferSrgb) {
    AssetManager assets(context, ".");
    const auto quad = createFullscreenQuad(context);
    // 末格位于相邻 8 位显示码之间，半量化步长的扰动应得到两个码值。
    const float betweenCodes = std::pow((118.5f / 255.f + .055f) / 1.055f, 2.4f);
    const std::array gray{0.f, .0015f, .0031308f, .018f, .18f, .5f, 1.f, betweenCodes};
    constexpr int encoded[] = {0, 5, 10, 36, 118, 188, 255};
    std::array<glm::vec4, extent * extent> inputPixels;
    for (int y = 0; y < extent; ++y) {
        for (int x = 0; x < extent; ++x) inputPixels[y * extent + x] = glm::vec4(glm::vec3(gray[x % gray.size()]), 1.f);
    }
    TextureDesc inputDesc;
    inputDesc.width = inputDesc.height = extent;
    inputDesc.format = TextureFormat::RGBA32_Float;
    inputDesc.sampler.minFilter = inputDesc.sampler.magFilter = TexelFilter::Nearest;
    TextureUpload2D upload;
    upload.pixels = inputPixels.data();
    upload.sizeBytes = sizeof(inputPixels);
    const auto input = context.createTexture(inputDesc, &upload);
    require(quad && input, "presentation fixture creation failed");

    for (bool hardwareSrgb : {false, true}) {
        ShaderHandle handle(ShaderLibrary::ScreenShaderName());
        if (hardwareSrgb) handle.defines.push_back("SCREEN_FRAMEBUFFER_SRGB");
        const auto shader = assets.getShaderLibrary().getPassStrict(handle, ShaderPassType::Forward);
        require(shader != nullptr, "presentation shader missing");
        RenderTargetDesc outputDesc;
        outputDesc.debugName = "test/present-encoding";
        outputDesc.width = outputDesc.height = extent;
        outputDesc.colors.emplace_back();
        outputDesc.colors.front().format = hardwareSrgb ? TextureFormat::RGBA8_SRGB : TextureFormat::RGBA8_UNorm;
        RenderTarget output(context, outputDesc);
        require(output.isValid(), "presentation test attachment unavailable");

        const auto present = [&](int levels) {
            beginFrame();
            setFramebufferSrgb(hardwareSrgb);
            require(context.beginRendering(output.framebuffer()), "presentation test pass failed");
            DepthStencilState depth;
            depth.depthTest = depth.depthWrite = false;
            context.setDepthStencilState(depth);
            GraphicsPipeline pipeline;
            pipeline.shader = shader.get();
            pipeline.rasterizationState.cullMode = CullMode::None;
            context.bindPipeline(pipeline);
            shader->setInt("screenTexture", 0);
            shader->setVec3("outputQuantizationLevels", glm::vec3(static_cast<float>(levels)));
            shader->setInt("ditherSeed", 13);
            {
                const ScopedOpenGLShaderDither dither(context.backend() == RenderBackend::OpenGL && levels > 0);
                context.bindTexture2D(0, input.get());
                context.draw(*quad, 0, 6);
            }
            context.endRendering();
            setFramebufferSrgb(false);
            endFrame();
        };
        present(0);
        for (int x = 0; x < 7; ++x) {
            const auto actual = readPixel(*output.colorTexture(), x, extent / 2);
            const float expected = encoded[x] / 255.0f;
            require(glm::all(glm::lessThanEqual(glm::abs(actual - glm::vec4(glm::vec3(expected), 1.0f)),
                glm::vec4(1.01f / 255.0f))), "presentation did not produce the expected sRGB gray level");
        }

        present(255);
        unsigned lower = 0, upper = 0;
        for (int y = 0; y < 16; ++y) {
            const auto actual = readPixel(*output.colorTexture(), 7, y);
            const long redCode = std::lround(actual.r * 255.f);
            require((redCode == 118 || redCode == 119) && actual.r == actual.g && actual.r == actual.b && actual.a == 1.f,
                "display dither changed the gray axis or exceeded the neighboring output codes");
            if (redCode == 118) ++lower;
            else ++upper;
        }
        require(lower > 0 && upper > 0, "display dither did not distribute the half-code input");
        std::cout << (context.backend() == RenderBackend::Vulkan ? "Vulkan" : "OpenGL")
            << (hardwareSrgb ? " hardware sRGB" : " shader sRGB") << " dither counts 118/119=" << lower << '/' << upper << '\n';
    }
}

void verifyColorResolve(RenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame,
    const ReadPixel& readPixel, const FrameCallback& injectFrameError = {}) {
    TextureDesc rejected;
    rejected.width = rejected.height = extent;
    rejected.format = TextureFormat::RGBA32_Float;
    rejected.usage = TextureUsage::ColorAttachment | TextureUsage::ResolveSource;
    require(!context.supportsAttachmentSamples(rejected.format, rejected.usage, 1) && !context.createTexture(rejected),
        "a single-sample resolve source passed capability or allocation validation");
    for (TextureFormat format : {TextureFormat::RGBA8_SRGB, TextureFormat::BGRA8_SRGB}) {
        rejected.format = format;
        rejected.samples = 1;
        rejected.usage = TextureUsage::ColorAttachment | TextureUsage::ResolveDestination;
        require(!context.supportsAttachmentSamples(format, rejected.usage, rejected.samples) && !context.createTexture(rejected),
            "an sRGB resolve destination passed capability or allocation validation");
        rejected.samples = 4;
        rejected.usage = TextureUsage::ColorAttachment | TextureUsage::ResolveSource;
        require(!context.supportsAttachmentSamples(format, rejected.usage, rejected.samples) && !context.createTexture(rejected),
            "an sRGB resolve source passed capability or allocation validation");
    }

    constexpr auto format = TextureFormat::RGBA32_Float;
    const auto sourceUsage = TextureUsage::ColorAttachment | TextureUsage::ResolveSource;
    unsigned int samples = 4;
    while (samples > 1 && !context.supportsAttachmentSamples(format, sourceUsage, samples)) samples /= 2;
    if (samples == 1) {
        std::cout << "Color resolve draw skipped: multisampled RGBA32F attachment unavailable.\n";
        return;
    }
    const glm::vec4 clearColors[] = {{.25f, .5f, .75f, 1.0f}, {.75f, .25f, .5f, 1.0f}};
    RenderTargetDesc desc;
    desc.debugName = "test/resolve-source";
    desc.width = desc.height = extent;
    desc.samples = samples;
    for (const auto& clear : clearColors) {
        auto& color = desc.colors.emplace_back();
        color.format = format;
        color.clearColor = clear;
    }
    RenderTarget source(context, desc);
    desc.debugName = "test/resolve-destination";
    desc.samples = 1;
    for (auto& color : desc.colors) color.resolveDestination = true;
    RenderTarget destination(context, desc);
    require(source.isValid() && destination.isValid(), "could not allocate the color resolve test targets");

    FrameBufferInfo repeated;
    repeated.colorAttachments = destination.framebuffer().colorAttachments;
    repeated.colorAttachments[1].texture = repeated.colorAttachments[0].texture;
    require(!compatibleColorResolve(source.framebuffer(), repeated), "two resolve outputs reference the same texture");
    context.prepareFramebuffer(repeated);
    const auto beginResolveFrame = [&] {
        beginFrame();
        require(context.beginRendering(source.framebuffer()), "could not begin the multisampled test pass");
        context.endRendering();
        for (std::size_t i = 0; i < desc.colors.size(); ++i) {
            require(context.transitionTexture(*source.colorTexture(i), TextureAccess::ResolveSource, {}) &&
                context.transitionTexture(*destination.colorTexture(i), TextureAccess::ResolveDestination, {}),
                "could not prepare color resolve access");
        }
    };
    beginResolveFrame();
    require(!context.resolveColors(source.framebuffer(), repeated), "backend resolved into a repeated destination");
    require(context.resolveColors(source.framebuffer(), destination.framebuffer()), "valid two-color resolve failed");
    endFrame();
    for (std::size_t i = 0; i < desc.colors.size(); ++i) {
        const auto pixel = readPixel(*destination.colorTexture(i), extent / 2, extent / 2);
        require(glm::length(pixel - clearColors[i]) < .001f, "color resolve did not preserve each attachment's contents");
    }
    RenderTargetPool pool(context);
    RenderGraph graph(&pool);
    for (auto& color : desc.colors) {
        color.loadAction = AttachmentAction::Load;
        color.clearColor = glm::vec4(0.f);
    }
    const auto loaded = graph.createTransientFramebuffer("load resolved colors", desc);
    std::vector<RenderGraphResourceAccess> resolveAccess;
    for (std::size_t slot = 0; slot < loaded.colors.size(); ++slot) {
        const auto src = graph.importInitializedTexture("MSAA source", *source.colorTexture(slot));
        resolveAccess.emplace_back(src, TextureAccess::ResolveSource);
        resolveAccess.emplace_back(loaded.colors[slot], TextureAccess::ResolveDestination);
    }
    const auto loadPass = graph.reservePass();
    const auto resolvePass = graph.addPass("resolve into load attachments", std::move(resolveAccess), [&](RenderContext*) {
        auto* target = graph.getRenderTarget(loaded.colors[0]);
        require(target && context.resolveColors(source.framebuffer(), target->framebuffer()), "graph color resolve failed");
        return RenderGraphPassResult::Success;
    });
    std::vector<RenderGraphResourceAccess> loads;
    for (auto color : loaded.colors) loads.emplace_back(color, TextureAccess::ColorAttachment).producer = resolvePass;
    require(graph.definePass(loadPass, "load both resolved colors", std::move(loads), [&](RenderContext*) {
        require(context.beginRendering(graph.getRenderTarget(loaded.colors[0])->framebuffer()), "could not load resolved colors");
        context.endRendering();
        return RenderGraphPassResult::Success;
    }), "failed to define deferred load pass");
    const auto inputReport = graph.inspectRequiredInputs();
    require(inputReport.validOrder && inputReport.missing.empty() && pool.stats().acquireCount == 0,
        "forward resolve inputs were reported missing or inspection acquired a target");
    beginFrame();
    const bool loadedFrame = graph.execute(&context);
    endFrame();
    require(loadedFrame && graph.stats().skippedPassCount == 0 && graph.stats().failedPassCount == 0,
        "load skipped a transient attachment initialized by resolve");
    for (std::size_t slot = 0; slot < loaded.colors.size(); ++slot)
        require(glm::length(readPixel(*graph.getTexture(loaded.colors[slot]), extent / 2, extent / 2) - clearColors[slot]) < .001f,
            "transient load did not preserve resolved HDR color");

    if (injectFrameError) {
        beginResolveFrame();
        injectFrameError();
        const bool resolved = context.resolveColors(source.framebuffer(), destination.framebuffer());
        endFrame();
        require(!resolved, "Vulkan accepted a color resolve after a current-frame validation error");
    }
}

void submitVulkanDiagnostic(VkInstance instance, const char* message) {
    // 触发真实的调试回调，同时保持录制的 GPU 命令有效。
    const auto submitDiagnostic = reinterpret_cast<PFN_vkSubmitDebugUtilsMessageEXT>(
        vkGetInstanceProcAddr(instance, "vkSubmitDebugUtilsMessageEXT"));
    require(submitDiagnostic != nullptr, "could not load the Vulkan debug callback entry point");
    VkDebugUtilsMessengerCallbackDataEXT diagnostic{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT};
    diagnostic.pMessageIdName = "render-engine-test";
    diagnostic.pMessage = message;
    submitDiagnostic(instance, VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
        VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, &diagnostic);
}

void verifyVulkanSubmissionHistory(VulkanRenderContext& context, const FrameCallback& beginFrame, const FrameCallback& endFrame) {
    // 独立运行时也使用组合回归原先传入的 97×61 场景尺寸。
    context.windowsWidth = 97;
    context.windowsHeight = 61;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    Scene scene("Submission boundary");
    require(addViewerBloomSample(scene, assets), "missing submission geometry");
    Camera camera(glm::vec3(0,0,3));
    RenderFrameOptions options;
    options.upscaler = UpscalerMode::NativeTaa;
    options.exportColorClippedHistory = true;
    beginFrame();
    const auto batch = context.recordingSubmission();
    require(batch && !batch->submitted, "Vulkan prematurely reported a submission");
    require(renderer.renderFrame(scene, camera, options).nativeTaaApplied, "missing first temporal recording");
    const auto repeated = renderer.renderFrame(scene, camera, options);
    require(repeated.nativeTaaApplied && repeated.viewHistoryStatus == ViewHistoryStatus::PreviousFrameNotSubmitted &&
        !repeated.previousSceneHistory && !repeated.previousSampling && !batch->submitted,
        "two recordings consumed unsubmitted history");
    endFrame();
    require(batch->submitted && !context.recordingSubmission(), "Vulkan did not confirm its completed submission");
    beginFrame();
    const auto next = context.recordingSubmission();
    const auto continued = renderer.renderFrame(scene, camera, options);
    require(next && next != batch && !next->submitted && continued.nativeTaaApplied && continued.previousSampling &&
        continued.colorClippedSceneHistory, "next recording did not consume the submitted history");
    endFrame();
    require(next->submitted, "second Vulkan submission was not confirmed");
}

void verifyVulkanValidationRecovery(VulkanRenderContext& context, VkInstance instance,
    const FrameCallback& beginFrame, const FrameCallback& endFrame) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    const auto input = display_tests::createEdgeScene(assets);
    require(input.instances.front().meshResource != nullptr, "Vulkan recovery fixture geometry unavailable");
    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.display.enabled = true;
    beginFrame();
    require(context.validationErrors() == 0, "unexpected Vulkan validation error before diagnostic injection");
    submitVulkanDiagnostic(instance, "Expected injected diagnostic for Vulkan frame recovery");
    const auto failed = renderer.renderFrame(input, camera, options);
    endFrame();
    require(!failed.color && !failed.displayColor && context.validationErrors() == 1,
        "the Vulkan frame with an injected validation error published colors");

    beginFrame();
    const auto recovered = renderer.renderFrame(input, camera, options);
    endFrame();
    require(recovered.color && recovered.displayColor,
        "a historical Vulkan validation error blocked the next frame's HDR or display colors");
    require(std::abs(context.readColorPixel(*recovered.color, 14, 24).r - 3.0f) < .001f,
        "the recovered Vulkan frame did not contain the current scene");
    context.waitIdle();
    require(context.validationErrors() == 1, "Vulkan recovery lost the diagnostic or produced unexpected validation errors");
}
} // 匿名命名空间结束

int main(int argc, char** argv) {
    if (!gpu_test::validArguments(gpu_test::Suite::Parity, argc, argv)) {
        std::cerr << "Invalid GPU test arguments\n";
        return 2;
    }
    if (!glfwInit()) return 1;
    Logger::Initialize("logs/backend-parity", false);
    int result = 0;
    const auto run = [&] {
        const bool captureViewerGallery = argc >= 3 && std::string_view(argv[1]) == "--capture-viewer-gallery";
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, captureViewerGallery ? 3 : 2);
        glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
        Window glWindow(glfwCreateWindow(extent, extent, "OpenGL backend regression", nullptr, nullptr), glfwDestroyWindow);
        if (captureViewerGallery && !glWindow) {
            std::cout << "Viewer gallery is using the normal OpenGL 4.2 fallback\n";
            glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
            glWindow.reset(glfwCreateWindow(extent, extent, "OpenGL backend regression", nullptr, nullptr));
        }
        require(glWindow != nullptr, "OpenGL regression window creation failed");
        glfwMakeContextCurrent(glWindow.get());
        require(gladLoadGLLoader(reinterpret_cast<GLADloadproc>(glfwGetProcAddress)) != 0, "GLAD initialization failed");

        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        Window vkWindow(glfwCreateWindow(extent, extent, "Vulkan backend regression", nullptr, nullptr), glfwDestroyWindow);
        require(vkWindow != nullptr, "Vulkan regression window creation failed");
        std::uint32_t extensionCount = 0;
        const auto extensions = glfwGetRequiredInstanceExtensions(&extensionCount);
        require(extensions && extensionCount, "Vulkan surface extensions are unavailable");
        TransparentFogVulkanContext vulkan;
        require(!vulkan.deviceInfo() && !vulkan.computeCapabilities(), "uninitialized Vulkan context reported device capabilities");
        VkInstance vkInstance = VK_NULL_HANDLE;
        vulkan.initialize(std::vector<const char*>(extensions, extensions + extensionCount),
            [&](VkInstance instance, VkSurfaceKHR* surface) {
                vkInstance = instance;
                return glfwCreateWindowSurface(instance, vkWindow.get(), nullptr, surface);
            }, true);
        ShadowTestOpenGLContext gl;
        const auto glInfo = gl.deviceInfo();
        require(glInfo && glInfo->apiMajor == glfwGetWindowAttrib(glWindow.get(), GLFW_CONTEXT_VERSION_MAJOR) &&
            glInfo->apiMinor == glfwGetWindowAttrib(glWindow.get(), GLFW_CONTEXT_VERSION_MINOR),
            "reported OpenGL version differs from the active GLFW context");
        GLint textureLimit = 0, drawBufferLimit = 0, attachmentLimit = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &textureLimit);
        glGetIntegerv(GL_MAX_DRAW_BUFFERS, &drawBufferLimit);
        glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS, &attachmentLimit);
        require(glInfo->maxTexture2DDimension == static_cast<std::uint32_t>(textureLimit) &&
            glInfo->maxSimultaneousColorOutputs == static_cast<std::uint32_t>((std::min)(drawBufferLimit, attachmentLimit)),
            "reported OpenGL limits differ from the active context");
        reportAaDevice("OpenGL", glInfo);
        verifyOpenGLComputeLimits(*glInfo);
        require(gl.computeCapabilities() || gl.maxFragmentStorageBuffers() == 0,
            "OpenGL without storage capability reported fragment storage slots");
        const auto vkInfo = vulkan.deviceInfo();
        require(vkInfo && vkInfo->computeWorkGroups, "selected Vulkan physical device did not report compute limits");
        reportAaDevice("Vulkan", vkInfo);
        const auto readGLPixels = [&](const Texture2D& texture) {
            std::vector<glm::vec4> pixels(texture.width() * texture.height());
            gl.bindTexture2D(0, &texture);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, pixels.data());
            require(glGetError() == GL_NO_ERROR, "OpenGL readback failed");
            return pixels;
        };
        const auto readGL = [&](const Texture2D& texture, int x, int y) {
            return readGLPixels(texture)[y * texture.width() + x];
        };
        const auto beginVulkan = [&] {
            glfwPollEvents();
            require(vulkan.beginFrame(extent, extent), "Vulkan regression could not acquire a frame");
        };
        const auto endVulkan = [&] {
            FrameBufferInfo screen;
            ColorAttachment color;
            color.texture = &vulkan.backbuffer();
            color.clearColor = glm::vec4(0.0f);
            screen.colorAttachments.push_back(color);
            require(vulkan.beginRendering(screen), "Vulkan presentation attachment unavailable");
            vulkan.endRendering();
            vulkan.present();
        };
        const auto readVulkan = [&](const Texture2D& texture, int x, int y) {
            return vulkan.readColorPixel(texture, x, y);
        };
        const auto noop = [] {};
        const std::string_view testMode = argc > 1 ? argv[1] : "";
        if (argc == 3 && testMode == "--verify-display-effects") {
            const std::filesystem::path directory = argv[2];
            const bool glIsolated = verifyDisplayEffects(gl, "OpenGL", noop, noop, readGL, directory);
            const bool vkIsolated = verifyDisplayEffects(vulkan, "Vulkan", beginVulkan, endVulkan, readVulkan, directory);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "registered display effects reported Vulkan validation errors");
            require(glIsolated && vkIsolated, "an incomplete effect used the state of another draw");
            return;
        }
        if (argc == 3 && testMode == "--save-viewer-character") {
            verifyViewerCharacterProject(gl, ViewerLegacyScene::OpenGL, argv[2], true);
            return;
        }
        if (argc == 3 && testMode == "--open-viewer-character") {
            verifyViewerCharacterProject(vulkan, ViewerLegacyScene::Vulkan, argv[2], false);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "reopened character project reported Vulkan validation errors");
            return;
        }
        if (argc == 3 && testMode == "--verify-viewer-project-switch") {
            verifyViewerProjectSwitch(gl, vulkan, argv[2]);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "legacy project compatibility reported Vulkan validation errors");
            return;
        }
        if (argc == 3 && testMode == "--save-viewer-workbench-fixture") {
            AssetManager assets(gl, ".");
            ViewerSession session(assets, ViewerSceneKind::PbrGrid, ViewerLegacyScene::OpenGL, {}, {});
            auto& scene = session.scene();
            const auto nodes = scene.getMeshNodes();
            const auto sphere = std::find_if(nodes.begin(), nodes.end(), [](const SceneNode* node) {
                return node->GetName() == viewer_project_replay::sphereName;
            });
            require(sphere != nodes.end() && (*sphere)->getMeshes().size() == 1,
                "could not find the workbench project's replay sphere");
            auto& mesh = *(*sphere)->getMeshes().front();
            const auto target = MaterialTarget::capture(scene, mesh, MaterialScope::Instance);
            auto& document = session.document();
            const auto color = viewer_project_replay::savedColor;
            require(target && mesh.resolvedMaterial().diffuseColor != color &&
                editMaterial(document.history(), scene, *target, {{"baseColor", color}}) && document.save(argv[2]),
                "could not save the distinguished workbench project's replay color");
            return;
        }
        if (captureViewerGallery) {
            require(argc <= 4, "expected gallery output directory and optional unsigned tick");
            const std::filesystem::path output = argv[2];
            unsigned tick = 30;
            if (argc == 4) {
                const std::string_view argument = argv[3];
                const auto* end = argument.data() + argument.size();
                const auto parsed = std::from_chars(argument.data(), end, tick);
                require(parsed.ec == std::errc{} && parsed.ptr == end, "expected an unsigned gallery tick");
            }
            std::filesystem::create_directories(output);
            for (const auto* id : {"pbr", "local-fog", "motion", "character"}) {
                const auto* scene = findViewerScene(id);
                require(scene, "viewer gallery scene missing from the shared registry");
                const auto openGL = captureViewerGalleryScene("opengl", *scene, tick, gl, ViewerLegacyScene::OpenGL,
                    noop, noop, readGLPixels, output);
                const auto vk = captureViewerGalleryScene("vulkan", *scene, tick, vulkan, ViewerLegacyScene::Vulkan,
                    beginVulkan, endVulkan, [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); }, output);
                if (scene->kind == ViewerSceneKind::LocalFog && openGL.fog != vk.fog) {
                    std::cout << "Gallery local fog produced different applied modes; compare same-mode window and offscreen images\n";
                    continue;
                }
                double difference = 0.;
                for (std::size_t i = 0; i < openGL.rgb.size(); ++i) difference += std::abs(int(openGL.rgb[i]) - int(vk.rgb[i]));
                const auto mean = difference / openGL.rgb.size();
                std::cout << "Gallery GL/VK same-tick RGB8 mean difference " << id << ": " << mean << '\n';
                require(mean < 1., "viewer gallery offscreen backends differed at the same tick");
            }
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "viewer gallery reported Vulkan validation errors");
            return;
        }
        if (testMode == "--verify-character-tick") {
            const auto glCharacter = verifyVampireTick("OpenGL", gl, noop, noop, readGL, readGLPixels);
            const auto vkCharacter = verifyVampireTick("Vulkan", vulkan, beginVulkan, endVulkan, readVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); }, glCharacter.probe);
            const auto initialShadowDifference = changedShadowPixels(glCharacter.initialShadow, vkCharacter.initialShadow);
            const auto movingShadowDifference = changedShadowPixels(glCharacter.movingShadow, vkCharacter.movingShadow);
            std::cout << "Vampire cross-backend shadow differing pixels .500/.625: " << initialShadowDifference
                      << '/' << movingShadowDifference << '\n';
            require(std::abs(glCharacter.depth - vkCharacter.depth) < .00002f &&
                glm::length(glCharacter.motion - vkCharacter.motion) < .1f &&
                glm::length(glCharacter.toon - vkCharacter.toon) < .04f &&
                glm::length(glCharacter.lit - vkCharacter.lit) < .04f &&
                initialShadowDifference < 12 && movingShadowDifference < 12,
                "OpenGL and Vulkan differed at the same imported Vampire tick");
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vampire comparison reported Vulkan validation errors");
            return;
        }
        if (testMode == "--verify-wire") {
            verifyWireStability(gl, noop, noop, readGL, {});
            verifyWireStability(vulkan, beginVulkan, endVulkan, readVulkan, {});
            return;
        }
        if (testMode == "--verify-transparent-fog") {
            const bool volumeAvailable = vulkan.supportsStorageImageFormat(TextureFormat::RGBA16_Float, TextureKind::ThreeD);
            volume_test::verifyTransparentFog(vulkan, "Vulkan", beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); }, volumeAvailable,
                [&] { vulkan.rejectNextFogMedium(); });
            require(!volumeAvailable || vulkan.rejectedMedium(), "Vulkan did not reject the second fog slot");
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan transparent fog produced validation errors");
            return;
        }
        if (testMode == "--verify-froxel-history") {
            const auto caps = vulkan.computeCapabilities();
            if (!caps || caps->maxStorageImagesPerStage < 3 || caps->maxStorageImageBindings < 4 ||
                !vulkan.supportsStorageImageFormat(TextureFormat::RGBA16_Float, TextureKind::ThreeD)) {
                result = 77;
                return;
            }
            volume_test::verifyFroxelHistory(vulkan, "Vulkan", beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan fog history produced validation errors");
            return;
        }
        if (testMode == "--verify-local-light-fog") {
            const auto caps = vulkan.computeCapabilities();
            if (!caps || caps->maxStorageBuffersPerStage < 9 || caps->maxStorageBufferBindings < 12 ||
                !vulkan.supportsStorageImageFormat(TextureFormat::RGBA16_Float, TextureKind::ThreeD)) {
                result = 77;
                return;
            }
            volume_test::verifyFroxelLocalLighting(vulkan, "Vulkan", beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            if (caps->maxSampledTextureBindings > 12 && caps->maxSampledTexturesPerStage >= 2)
                volume_test::verifyFroxelLocalShadows(vulkan, "Vulkan", beginVulkan, endVulkan,
                    [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            volume_test::verifyFogKeepsSurfaceClusters(vulkan, "Vulkan", beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan clustered fog produced validation errors");
            return;
        }
        if (testMode == "--verify-directional-fog") {
            if (!vulkan.supportsStorageImageFormat(TextureFormat::RGBA16_Float, TextureKind::ThreeD)) {
                result = 77;
                return;
            }
            volume_test::verifyFroxelDirectionalLighting(vulkan, "Vulkan", beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan directional fog produced validation errors");
            return;
        }
        if (testMode == "--verify-froxel-fog") {
            volume_test::verifyFroxelFog(vulkan, "Vulkan", beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan froxel fog produced validation errors");
            return;
        }
        if (testMode == "--verify-analytic-fog") {
            volume_test::verifyAnalyticFog(vulkan, "Vulkan", beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan analytic fog produced validation errors");
            return;
        }
        if (testMode == "--verify-weighted-transparency") {
            surface_test::verifyWeightedTransparency(vulkan, "Vulkan", beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan weighted transparency produced validation errors");
            return;
        }
        if (testMode == "--verify-transmission") {
            surface_test::verifySceneTransmission(vulkan, "Vulkan", beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan transmission produced validation errors");
            return;
        }
        if (testMode == "--verify-ssr-trace") {
            surface_test::verifyScreenSpaceReflection(vulkan, "Vulkan", true, beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan SSR trace produced validation errors");
            return;
        }
        if (testMode == "--verify-hi-z") {
            surface_test::verifyDepthHierarchy(vulkan, "Vulkan", true, beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan Hi-Z produced validation errors");
            return;
        }
        if (testMode == "--verify-ssao" || testMode == "--verify-gtao") {
            surface_test::verifyScreenSpaceAo(vulkan, "Vulkan", beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); }, {},
                testMode == "--verify-gtao" ? ScreenSpaceAoAlgorithm::Gtao : ScreenSpaceAoAlgorithm::Ssao);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan SSAO produced validation errors");
            return;
        }
        if (testMode == "--verify-opaque-color") {
            surface_test::verifyOpaqueColor(vulkan, "Vulkan", beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan opaque color produced validation errors");
            return;
        }
        const bool capturePbrGrid = argc == 3 && std::string_view(argv[1]) == "--capture-pbr-grid";
        if (capturePbrGrid || testMode == "--verify-pbr-grid") {
            std::filesystem::path path;
            if (capturePbrGrid) {
                path = argv[2];
                std::filesystem::create_directories(path);
                require(std::filesystem::is_empty(path), "the PBR grid capture directory must be empty");
            }
            const auto* output = capturePbrGrid ? &path : nullptr;
            const auto glGrid = shader_test::verifyPbrGrid(gl, "OpenGL", noop, noop, readGLPixels, output);
            const auto vkGrid = shader_test::verifyPbrGrid(vulkan, "Vulkan", beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); }, output);
            const auto equivalent = [](float first, float second) {
                return std::abs(first - second) < (std::max)(.06f, .035f * (std::max)(first, second));
            };
            for (std::size_t row = 0; row < glGrid.peaks.size(); ++row) {
                for (std::size_t column = 0; column < glGrid.peaks[row].size(); ++column)
                    require(equivalent(glGrid.peaks[row][column], vkGrid.peaks[row][column]), "PBR HDR hotspot differed between backends");
            }
            vulkan.waitIdle();
            require(equivalent(glGrid.normalBefore, vkGrid.normalBefore) && equivalent(glGrid.normalAfter, vkGrid.normalAfter) &&
                equivalent(glGrid.tiltedLeft, vkGrid.tiltedLeft) && equivalent(glGrid.tiltedRight, vkGrid.tiltedRight) &&
                vulkan.validationErrors() == 0, "PBR normal response differed or Vulkan validation failed");
            return;
        }
        if (testMode == "--verify-ibl-cache") {
            shader_test::verifyIblCache(vulkan, "Vulkan", beginVulkan, endVulkan, readVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "IBL cache reported Vulkan validation errors");
            return;
        }
        if (testMode == "--verify-directional-shadow") {
            const auto glShadow = verifyDirectionalShadows(gl, noop, noop, readGL, "OpenGL");
            const auto vkShadow = verifyDirectionalShadows(vulkan, beginVulkan, endVulkan, readVulkan, "Vulkan");
            vulkan.waitIdle();
            require(std::abs(glShadow[0] - vkShadow[0]) < .025f && std::abs(glShadow[1] - vkShadow[1]) < .025f &&
                vulkan.validationErrors() == 0, "directional shadow result or validation diverged between backends");
            return;
        }
        if (testMode == "--verify-directional-cascades") {
            verifyDirectionalCascades(gl, noop, noop, readGL, "OpenGL");
            verifyDirectionalCascades(vulkan, beginVulkan, endVulkan, readVulkan, "Vulkan");
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "directional cascade atlas reported Vulkan errors");
            return;
        }
        if (testMode == "--verify-spot-shadows") {
            const auto glSpots = verifySpotShadows(gl, noop, noop, readGL, "OpenGL");
            const auto vkSpots = verifySpotShadows(vulkan, beginVulkan, endVulkan, readVulkan, "Vulkan");
            for (std::size_t index = 0; index < glSpots.size(); ++index)
                require(glm::length(glSpots[index] - vkSpots[index]) < .025f, "spot shadows differed between backends");
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "spot shadow atlas reported Vulkan errors");
            return;
        }
        if (testMode == "--verify-point-shadows") {
            const auto glFaces = verifyPointShadows(gl, noop, noop, readGL, "OpenGL");
            const auto vkFaces = verifyPointShadows(vulkan, beginVulkan, endVulkan, readVulkan, "Vulkan");
            for (std::size_t face = 0; face < glFaces.size(); ++face)
                require(std::abs(glFaces[face] - vkFaces[face]) < .025f, "point shadow face differed between backends");
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "point shadow atlas reported Vulkan errors");
            return;
        }
        if (testMode == "--verify-local-light-units") {
            verifyLocalLightUnits(gl, noop, noop, readGL, "OpenGL");
            verifyLocalLightUnits(vulkan, beginVulkan, endVulkan, readVulkan, "Vulkan");
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "local light units reported Vulkan errors");
            return;
        }
        if (testMode == "--verify-local-shadow-cache") {
            verifyLocalShadowCache(gl, noop, noop, readGL, "OpenGL", &gl);
            verifyLocalShadowCache(vulkan, beginVulkan, endVulkan, readVulkan, "Vulkan");
            verifyDeformedLocalShadowCache(gl, noop, noop, readGL, "OpenGL");
            verifyDeformedLocalShadowCache(vulkan, beginVulkan, endVulkan, readVulkan, "Vulkan");
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "local shadow cache reported Vulkan errors");
            return;
        }
        const bool captureDirectional = argc == 3 && std::string_view(argv[1]) == "--capture-directional-shadows";
        if (captureDirectional || testMode == "--verify-directional-shadow-quality") {
            std::filesystem::path path;
            if (captureDirectional) {
                path = argv[2];
                std::filesystem::create_directories(path);
                require(std::filesystem::is_empty(path), "the directional shadow capture directory must be empty");
            }
            const auto* evidence = captureDirectional ? &path : nullptr;
            verifyDirectionalShadowQuality(gl, noop, noop, readGLPixels, "OpenGL", evidence);
            verifyDirectionalShadowQuality(vulkan, beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); }, "Vulkan", evidence);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "directional quality validation reported errors");
            return;
        }
        if (testMode == "--verify-pipeline-cache") {
            verifyVulkanPipelineCache(vulkan, beginVulkan, endVulkan);
            verifyVulkanDescriptorCache(vulkan, beginVulkan, endVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan PSO cache regression reported validation errors");
            return;
        }
        if (testMode == "--verify-shader-layout") {
            shader_test::verifyProgramLayout(vulkan, "Vulkan");
            shader_test::verifyVariantPruning(vulkan);
            shader_test::verifyVertexInputArray(vulkan, "Vulkan", beginVulkan, endVulkan, readVulkan);
            shader_test::verifyBlockDrawBindings(vulkan, "Vulkan", beginVulkan, endVulkan, readVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan shader reflection reported validation errors");
            return;
        }
        if (testMode == "--verify-shader-includes") {
            shader_test::verifyIncludes(vulkan, "Vulkan", beginVulkan, endVulkan, readVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan shader include regression reported validation errors");
            return;
        }
        if (testMode == "--verify-auto-exposure") {
            const bool histogram = vulkan.supportsStorageImageFormat(TextureFormat::RGBA32_Float);
            compute_test::verifyAutoExposure(vulkan, "Vulkan", histogram, beginVulkan, endVulkan, readVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan automatic exposure validation reported errors");
            return;
        }
        if (testMode == "--verify-luminance") {
            if (!vulkan.supportsStorageImageFormat(TextureFormat::RGBA32_Float)) {
                std::cout << "Vulkan histogram storage image format is unavailable\n";
                result = 77;
                return;
            }
            compute_test::verifyLuminanceMeter(vulkan, "Vulkan", true, beginVulkan, endVulkan, readVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan luminance measurement validation reported errors");
            return;
        }
        if (testMode == "--verify-storage-volume") {
            if (!vulkan.supportsStorageImageFormat(TextureFormat::RGBA32_Float, TextureKind::ThreeD)) {
                std::cout << "Vulkan RGBA32F 3D storage images are unavailable\n";
                result = 77;
                return;
            }
            compute_test::verifyStorageVolume(vulkan, "Vulkan", beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan 3D storage image validation reported errors");
            return;
        }
        if (testMode == "--verify-compute-sampled") {
            const auto capabilities = vulkan.computeCapabilities();
            if (!capabilities || capabilities->maxSampledTexturesPerStage < 2 ||
                !vulkan.supportsStorageImageFormat(TextureFormat::RGBA32_Float)) {
                result = 77;
                return;
            }
            compute_test::verifyComputeSampledTextures(vulkan, "Vulkan", beginVulkan, endVulkan,
                [](const auto& dispatch) { return dispatch(); });
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan compute texture sampling reported validation errors");
            return;
        }
        if (testMode == "--verify-storage-image") {
            if (!vulkan.supportsStorageImageFormat(TextureFormat::RGBA32_Float)) {
                std::cout << "Vulkan RGBA32F storage images are unavailable\n";
                result = 77;
                return;
            }
            compute_test::verifyStorageImageGraph(vulkan, "Vulkan", beginVulkan, endVulkan, readVulkan);
            compute_test::verifyUploadedStorageMips(vulkan, "Vulkan", beginVulkan, endVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan storage image validation reported errors");
            return;
        }
        if (testMode == "--verify-cluster-list") {
            if (!vulkan.computeCapabilities()) {
                result = 77;
                return;
            }
            compute_test::verifyClusterLightLists(vulkan, "Vulkan", beginVulkan, endVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan cluster lists reported validation errors");
            return;
        }
        if (testMode == "--verify-forward-plus") {
            if (!vulkan.computeCapabilities() || vulkan.maxFragmentStorageBuffers() < 4) {
                result = 77;
                return;
            }
            compute_test::verifyForwardPlus(vulkan, "Vulkan", true, beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan Forward+ reported validation errors");
            return;
        }
        if (testMode == "--verify-compute-ssbo") {
            const auto capabilities = vulkan.computeCapabilities();
            if (!capabilities) {
                std::cout << "Selected Vulkan graphics/present queue does not support compute\n";
                result = 77;
                return;
            }
            auto wrongAccess = compute_test::transformPipeline();
            wrongAccess.storageBuffers.front().access = BufferAccess::StorageWrite;
            require(!vulkan.createComputePipeline(wrongAccess), "Vulkan accepted access inconsistent with SPIR-V");
            // 逻辑设备未启用 shaderFloat64，这个写入必须在 Vulkan 模块创建前被拒绝。
            const ComputePipelineDesc requiresFloat64{"tests/ssbo-float64", R"glsl(#version 430 core
layout(local_size_x = 1) in;
layout(std430, binding = 0) writeonly buffer Output { double value; } outputData;
void main() { outputData.value = 1.0lf; }
)glsl", {{0, BufferAccess::StorageWrite}}};
            const auto validationBefore = vulkan.validationErrors();
            const auto unsupported = vulkan.createComputePipeline(requiresFloat64);
            require(!unsupported && vulkan.validationErrors() == validationBefore,
                "Vulkan compute did not reject Float64 before module creation");
            compute_test::verifyComputeIndirectDraw(vulkan, *capabilities, "Vulkan", beginVulkan, endVulkan, readVulkan);
            if (vulkan.maxFragmentStorageBuffers())
                compute_test::verifyComputeFragmentStorage(vulkan, *capabilities, "Vulkan", beginVulkan, endVulkan, readVulkan);
            compute_test::verifyComputeFilePipeline(vulkan, "Vulkan", beginVulkan, endVulkan);
            compute_test::verifyStorageSequence(vulkan, *capabilities, "Vulkan", beginVulkan, endVulkan,
                [&](const auto& pipeline, const auto& bindings, BufferRange) {
                    require(vulkan.dispatch(pipeline, bindings, {3, 1, 1}), "first Vulkan SSBO dispatch failed");
                });
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan SSBO validation reported errors");
            return;
        }
        if (testMode == "--verify-render-scale") {
            verifyRenderScale(gl, noop, noop, readGL);
            verifyRenderScale(vulkan, beginVulkan, endVulkan, readVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan render scale validation reported errors");
            return;
        }
        if (testMode == "--verify-taau") {
            verifyTemporalUpscale(gl, noop, noop, readGL);
            verifyTemporalUpscale(vulkan, beginVulkan, endVulkan, readVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan TAAU validation reported errors");
            return;
        }
        if (testMode == "--verify-upscaler-fallback") {
            verifyExternalUpscalerFallback(gl, UpscalerAvailability::BackendUnsupported, noop, noop);
            verifyExternalUpscalerFallback(vulkan, UpscalerAvailability::SdkUnavailable, beginVulkan, endVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan upscaler fallback reported errors");
            return;
        }
        const std::string_view sdkTest = argc >= 2 ? argv[1] : "";
        if (sdkTest == "--verify-fsr" || sdkTest == "--verify-xess" || sdkTest == "--verify-dlss") {
            auto kind = ExternalUpscalerKind::Fsr;
            auto mode = UpscalerMode::Fsr;
            if (sdkTest == "--verify-xess") {
                kind = ExternalUpscalerKind::Xess;
                mode = UpscalerMode::Xess;
            } else if (sdkTest == "--verify-dlss") {
                kind = ExternalUpscalerKind::Dlss;
                mode = UpscalerMode::Dlss;
            }
            const auto availability = vulkan.externalUpscalerAvailability(kind);
            if (availability != UpscalerAvailability::Available) {
                std::cout << upscalerModeText(mode) << " availability=" << upscalerAvailabilityText(availability) << '\n';
                result = 77;
                return;
            }
            verifySdkUpscale(vulkan, beginVulkan, endVulkan, mode, argc > 2 ? std::filesystem::path(argv[2]) : std::filesystem::path{});
            return;
        }
        if (testMode == "--verify-gpu-timing") {
            // 测试用 glFinish 收齐读回证据；引擎计时器的 poll 不使用同步等待。
            verifyOpenGLFrameGpuTiming(gl, noop);
            verifyFrameGpuTiming(vulkan, beginVulkan, endVulkan, noop);
            verifyVulkanPassGpuTiming(vulkan, beginVulkan, endVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan asynchronous GPU timing reported errors");
            return;
        }
        if (testMode == "--verify-dynamic-resolution") {
            verifyDynamicResolutionRenderer(gl, noop, noop, [] { glFinish(); });
            verifyDynamicResolutionRenderer(vulkan, beginVulkan, endVulkan, noop);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan dynamic resolution reported errors");
            return;
        }
        if (testMode == "--verify-aa-combinations") {
            verifyAaCombinations(gl, noop, noop, readGL);
            verifyAaCombinations(vulkan, beginVulkan, endVulkan, readVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan AA combination validation reported errors");
            return;
        }
        if (testMode == "--verify-spatial-aa") {
            const auto glReference = verifySpatialAaReference(gl, noop, noop, readGL);
            const auto vkReference = verifySpatialAaReference(vulkan, beginVulkan, endVulkan, readVulkan);
            for (std::size_t i = 0; i < glReference.size(); ++i)
                require(std::abs(glReference[i] - vkReference[i]) < .005f, "spatial AA metrics differed between OpenGL and Vulkan");
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan spatial AA reference validation reported errors");
            return;
        }
        if (testMode == "--verify-smaa") {
            const auto glSmaa = verifySmaa(gl, noop, noop, readGL);
            const auto vkSmaa = verifySmaa(vulkan, beginVulkan, endVulkan, readVulkan);
            for (std::size_t i = 0; i < glSmaa.size(); ++i) {
                require(glm::length(glSmaa[i] - vkSmaa[i]) < .025f, "SMAA stage differed between OpenGL and Vulkan");
            }
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan SMAA validation reported errors");
            return;
        }
        if (testMode == "--verify-fxaa") {
            const auto glSamples = captureFxaa(gl, noop, noop, readGL, true);
            const auto vkSamples = captureFxaa(vulkan, beginVulkan, endVulkan, readVulkan, true);
            requireFxaaParity(glSamples, vkSamples);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan FXAA validation reported errors");
            return;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--capture-shutter") {
            ShutterCaptureWriter frames(argv[2]);
            verifyShutterBlur(gl, noop, noop, readGL, &frames);
            verifyShutterCoverage(gl, noop, noop, readGL, &frames);
            verifyShutterRotations(gl, noop, noop, readGL, &frames);
            return;
        }
        if (testMode == "--verify-shutter") {
            verifyShutterBlur(gl, noop, noop, readGL);
            verifyShutterBlur(vulkan, beginVulkan, endVulkan, readVulkan);
            verifyShutterCoverage(gl, noop, noop, readGL);
            verifyShutterCoverage(vulkan, beginVulkan, endVulkan, readVulkan);
            verifyShutterRotations(gl, noop, noop, readGL);
            verifyShutterRotations(vulkan, beginVulkan, endVulkan, readVulkan);
            verifyShutterSampleBudget(gl, noop, noop, readGL);
            verifyShutterSampleBudget(vulkan, beginVulkan, endVulkan, readVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan shutter validation reported errors");
            return;
        }
        if (testMode == "--verify-volume-profiles") {
            volume_test::verifyProfileRendering(vulkan, "Vulkan", beginVulkan, endVulkan, readVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan volume profile validation reported errors");
            return;
        }
        if (testMode == "--verify-optics") {
            compute_test::verifyDepthOfFieldAndLens(vulkan, "Vulkan", beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan DoF and display lens validation reported errors");
            return;
        }
        if (testMode == "--verify-scene-grade") {
            compute_test::verifySceneGrade(vulkan, "Vulkan", beginVulkan, endVulkan, readVulkan);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan scene grade validation reported errors");
            return;
        }
        const bool displayColorTest = testMode == "--verify-display-color";
        if (displayColorTest) {
            compute_test::verifyFilmicCurve(gl, "OpenGL", noop, noop, readGL);
            compute_test::verifyFilmicCurve(vulkan, "Vulkan", beginVulkan, endVulkan, readVulkan);
        }
        const auto verifyEncoding = [&] {
            verifyPresentationEncoding(gl, noop, noop, readGL, [](bool enabled) {
                if (enabled) glEnable(GL_FRAMEBUFFER_SRGB);
                else glDisable(GL_FRAMEBUFFER_SRGB);
            });
            verifyPresentationEncoding(vulkan, beginVulkan, endVulkan, readVulkan, [](bool) {});
        };
        if (displayColorTest) {
            verifyEncoding();
            verifyRgb565Presentation(gl);
            vulkan.waitIdle();
            require(vulkan.validationErrors() == 0, "Vulkan display color validation reported errors");
            return;
        }
        constexpr std::string_view sectionPrefix = "--parity-";
        const bool selectedSection = testMode.substr(0, sectionPrefix.size()) == sectionPrefix;
        require(argc == 1 || selectedSection || testMode == "--capture-taa" ||
            selectBenchmark(std::string(testMode)).has_value(), "unhandled backend test mode");
        unsigned int expectedDiagnostics = 0;
        bool verified = false;
        const auto runParitySection = [&](std::string_view name, const auto& verify) {
            if (selectedSection && testMode.substr(sectionPrefix.size()) != name) return;
            verify();
            verified = true;
            Logger::Info("Backend parity section complete: " + std::string(name));
        };
        runParitySection("scene", [&] {
            verifyEncoding();
            const auto openGL = capture(gl, noop, noop, readGL);
            const auto explicitApi = capture(vulkan, beginVulkan, endVulkan, readVulkan);
            for (std::size_t index = 0; index < openGL.size(); ++index) {
                const auto& reference = openGL[index];
                const auto& candidate = explicitApi[index];
                require(reference.visible == candidate.visible && reference.picked == candidate.picked,
                    "OpenGL and Vulkan culling or picking differed");
                const float delta = glm::length(reference.color - candidate.color);
                if (!std::isfinite(delta) || delta >= .025f) {
                    std::cerr << "HDR difference at scenario " << index << ": OpenGL("
                        << reference.color.r << ", " << reference.color.g << ", " << reference.color.b << ") Vulkan("
                        << candidate.color.r << ", " << candidate.color.g << ", " << candidate.color.b << ")\n";
                    throw std::runtime_error("OpenGL and Vulkan PBR colors differed");
                }
                require(glm::length(reference.displayColor - candidate.displayColor) < .025f,
                    "OpenGL and Vulkan tone-mapped linear colors differed");
            }
            const auto openGLHost = captureDirect(gl, noop, noop, readGL);
            verifyUploadRetirement(vulkan, beginVulkan, endVulkan);
            const auto vulkanHost = captureDirect(vulkan, beginVulkan, endVulkan, readVulkan);
            for (std::size_t index = 0; index < openGLHost.size(); ++index) {
                const float delta = glm::length(openGLHost[index] - vulkanHost[index]);
                require(std::isfinite(delta) && delta < .025f, "direct submission differed between OpenGL and Vulkan");
            }
            const auto openGLFxaa = captureFxaa(gl, noop, noop, readGL);
            const auto vulkanFxaa = captureFxaa(vulkan, beginVulkan, endVulkan, readVulkan);
            requireFxaaParity(openGLFxaa, vulkanFxaa);
            verifyCameraHistory(gl, noop, noop, readGL);
            verifyCameraHistory(vulkan, beginVulkan, endVulkan, readVulkan);
            verifyTransientAttachments(gl, noop, noop, readGL);
            verifyTransientAttachments(vulkan, beginVulkan, endVulkan, readVulkan);
            verifyFramebufferLifetimes(gl, noop, noop, readGL);
            verifyFramebufferLifetimes(vulkan, beginVulkan, endVulkan, readVulkan);
            verifyTransientAttachmentActions(gl, noop, noop, readGL);
            verifyTransientAttachmentActions(vulkan, beginVulkan, endVulkan, readVulkan);
            verifyMsaa("OpenGL", gl, noop, noop, readGL);
            verifyMsaa("Vulkan", vulkan, beginVulkan, endVulkan, readVulkan);
        });
        runParitySection("deformation", [&] {
            verifyToonLighting("OpenGL", gl, noop, noop, readGL);
            verifyToonLighting("Vulkan", vulkan, beginVulkan, endVulkan, readVulkan);
            verifyToonOutline("OpenGL", gl, noop, noop, readGLPixels);
            verifyToonOutline("Vulkan", vulkan, beginVulkan, endVulkan,
                [&](const Texture2D& texture) { return vulkan.readColorPixels(texture); });
            verifyRigidVelocity("OpenGL", gl, noop, noop, readGL);
            verifyRigidVelocity("Vulkan", vulkan, beginVulkan, endVulkan, readVulkan);
            verifyNormalRoughness("OpenGL", gl, noop, noop, readGL);
            verifyNormalRoughness("Vulkan", vulkan, beginVulkan, endVulkan, readVulkan);
            verifyDeviceDeformation("OpenGL", gl, noop, noop, readGL);
            verifyDeviceDeformation("Vulkan", vulkan, beginVulkan, endVulkan, readVulkan);
            verifyDeformedVelocity("OpenGL", gl, noop, noop, readGL, [&] { gl.failSceneHdr = true; });
            verifyDeformedVelocity("Vulkan", vulkan, beginVulkan, endVulkan, readVulkan, [&] { vulkan.failSceneHdr = true; });
            const bool glPicking = verifyDeformedPickingPrecision("OpenGL", gl, noop, noop, readGL);
            const bool vkPicking = verifyDeformedPickingPrecision("Vulkan", vulkan, beginVulkan, endVulkan, readVulkan);
            require(glPicking && vkPicking, "an actually rendered deformed pixel could not select its mesh and slot");
        });
        runParitySection("projection", [&] {
            verifyBloomHalo(gl, noop, noop, readGL);
            verifyBloomHalo(vulkan, beginVulkan, endVulkan, readVulkan);
            const auto rectangular = selectedSection ? RectangularParity::Projection : RectangularParity::All;
            verifyRectangularBloom(gl, noop, noop, readGL, rectangular);
            verifyRectangularBloom(vulkan, beginVulkan, endVulkan, readVulkan, rectangular);
        });
        const bool capture = argc == 3 && std::string(argv[1]) == "--capture-taa";
        const auto directory = capture ? std::filesystem::path(argv[2]) : std::filesystem::path{};
        runParitySection("temporal", [&] {
            if (selectedSection) {
                verifyRectangularBloom(gl, noop, noop, readGL, RectangularParity::Temporal);
                verifyRectangularBloom(vulkan, beginVulkan, endVulkan, readVulkan, RectangularParity::Temporal);
            }
            verifyTemporalQuality(gl, noop, noop, readGL, capture ? directory / "gl" : directory);
            verifyTemporalQuality(vulkan, beginVulkan, endVulkan, readVulkan, capture ? directory / "vk" : directory);
        });
        const auto verifyWires = [&](WireParity group) {
            verifyWireStability(gl, noop, noop, readGL, capture ? directory / "gl" : directory, group);
            verifyWireStability(vulkan, beginVulkan, endVulkan, readVulkan, capture ? directory / "vk" : directory, group);
        };
        if (selectedSection) {
            runParitySection("wire_native", [&] { verifyWires(WireParity::NativeTaa); });
            runParitySection("wire_upscale", [&] { verifyWires(WireParity::Taau); });
        } else {
            runParitySection("wires", [&] { verifyWires(WireParity::All); });
        }
        runParitySection("submission", [&] {
            verifyColorResolve(gl, noop, noop, readGL);
            const std::string benchmarkOption = argc == 2 ? argv[1] : "";
            if (const auto suite = selectBenchmark(benchmarkOption)) {
                const SampleWindow window = benchmarkOption == "--measure-aa" ? SampleWindow{5, 15} : SampleWindow{30, 120};
                GLint timerBits = 0;
                glGetQueryiv(GL_TIME_ELAPSED, GL_QUERY_COUNTER_BITS, &timerBits);
                GLuint timer = 0;
                if (timerBits > 0) glGenQueries(1, &timer);
                measureFrames("OpenGL", *suite, window, gl, noop, noop,
                    [&] {
                        if (!timer) return false;
                        glBeginQuery(GL_TIME_ELAPSED, timer);
                        return true;
                    },
                    [] { glEndQuery(GL_TIME_ELAPSED); },
                    [&](double& milliseconds) {
                        GLuint64 nanoseconds = 0;
                        glGetQueryObjectui64v(timer, GL_QUERY_RESULT, &nanoseconds);
                        milliseconds = nanoseconds / 1.0e6;
                        return true;
                    });
                glDeleteQueries(1, &timer);
                measureFrames("Vulkan", *suite, window, vulkan, beginVulkan, endVulkan,
                    [&] { return vulkan.beginGpuTiming(); }, [&] { vulkan.endGpuTiming(); },
                    [&](double& milliseconds) { return vulkan.readGpuMilliseconds(milliseconds); });
            }
            verifyVulkanSubmissionHistory(vulkan, beginVulkan, endVulkan);
            require(vulkan.validationErrors() == 0, "Vulkan validation reported errors");
            verifyVulkanValidationRecovery(vulkan, vkInstance, beginVulkan, endVulkan);
            expectedDiagnostics = vulkan.validationErrors();
            verifyColorResolve(vulkan, beginVulkan, endVulkan, readVulkan, [&] {
                submitVulkanDiagnostic(vkInstance, "Expected injected diagnostic before Vulkan color resolve");
                ++expectedDiagnostics;
            });
        });
        require(verified, "unknown backend parity section");
        vulkan.waitIdle();
        require(vulkan.validationErrors() == expectedDiagnostics, "backend parity produced unexpected Vulkan validation errors");
        if (!selectedSection)
            Logger::Info("OpenGL and Vulkan HDR and display pixels, FXAA, winding, culling and picking agree. Direct host submission passed.");
    };
    try {
        run();
    }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    Logger::Shutdown();
    glfwTerminate();
    return result;
}
