#include "ViewerModelImport.h"
#include "ViewerScene.h"

#include <Engine/Assets/AssetManager.h>
#include <Engine/Base/Camera.h>
#include <Engine/Base/Logger.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Renderer/FullscreenQuad.h>
#include <Engine/Renderer/Renderer.h>

#include <RHI/Shader.h>
#include <RHI/Vulkan/VulkanRenderContext.h>
#define GLFW_INCLUDE_NONE
#include <glfw3.h>
#include "ViewerTemporalInput.h"
#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <tuple>

namespace {
using namespace realtimerenderingengine;

enum class Presentation { Scene, Clear };

Presentation presentFrame(VulkanRenderContext& context, const Texture2D* color, Shader* shader, const Geometry& quad,
    bool dither, std::uint32_t frameIndex) {
    FrameBufferInfo screen;
    ColorAttachment attachment;
    attachment.texture = &context.backbuffer();
    attachment.clearColor = glm::vec4(0.0f);
    screen.colorAttachments.push_back(attachment);

    if (color && shader && context.transitionTexture(*color, TextureAccess::ShaderSample, {}) &&
        context.beginRendering(screen)) {
        bool drawn = false;
        try {
            GraphicsPipeline pipeline;
            pipeline.shader = shader;
            pipeline.rasterizationState.cullMode = CullMode::None;
            DepthStencilState depth;
            depth.depthTest = depth.depthWrite = false;
            context.setDepthStencilState(depth);
            context.bindPipeline(pipeline);
            const auto format = context.backbuffer().desc().format;
            const bool eightBit = format == TextureFormat::BGRA8_SRGB || format == TextureFormat::BGRA8_UNorm ||
                format == TextureFormat::RGBA8_SRGB || format == TextureFormat::RGBA8_UNorm;
            shader->setInt("screenTexture", 0);
            shader->setVec3("outputQuantizationLevels", glm::vec3(dither && eightBit ? 255.f : 0.f));
            shader->setInt("ditherSeed", static_cast<int>(frameIndex & 0x7fffffffu));
            context.bindTexture2D(0, color);
            context.draw(quad, 0, 6);
            drawn = true;
        }
        catch (const std::runtime_error& error) {
            Logger::Warn(std::string("Vulkan presentation draw failed. ") + error.what());
        }
        context.endRendering();
        if (drawn && context.checkErrors("present color")) {
            context.present();
            return Presentation::Scene;
        }
    }
    // 即使显示处理或呈现准备失败，也要清除已获取的交换链图像。
    // present() 负责最终的布局转换，并消费获取图像时的信号量。
    if (!context.beginRendering(screen)) throw std::runtime_error("Vulkan cannot clear the acquired image.");
    context.endRendering();
    context.present();
    return Presentation::Clear;
}
} // 匿名命名空间结束

int runVulkanViewer(const std::string& rootPath, bool validation, bool smoke, const RenderFrameOptions& initialOptions,
    ViewerSceneKind sceneKind, const ViewerShadowOptions& shadowOptions, const ViewerImportOptions& imports) {
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, smoke ? GLFW_FALSE : GLFW_TRUE);
    std::unique_ptr<GLFWwindow, decltype(&glfwDestroyWindow)> window(
        glfwCreateWindow(800, 600, "Render Engine | Vulkan", nullptr, nullptr), glfwDestroyWindow);
    if (!window) return 1;
    try {
        std::uint32_t count = 0;
        const auto extensions = glfwGetRequiredInstanceExtensions(&count);
        if (!extensions || !count) throw std::runtime_error("GLFW could not find Vulkan window extensions.");
        VulkanRenderContext context;
        context.initialize(std::vector<const char*>(extensions, extensions + count), [&](VkInstance instance, VkSurfaceKHR* surface) {
            return glfwCreateWindowSurface(instance, window.get(), nullptr, surface);
        }, validation);

        AssetManager assets(context, rootPath);
        Scene scene("Vulkan viewer");
        ViewerModelImport loader(assets, scene, imports);
        ViewerTemporalDemo demo;
        SceneNode* fogShadowCaster = nullptr;
        const bool temporalDemo = sceneKind == ViewerSceneKind::Temporal;
        Camera camera(temporalDemo ? glm::vec3(0, 0, 3.f) : glm::vec3(0, 1.75f, 2.f),
            glm::vec3(0, 1, 0), -90.0f, temporalDemo ? 0.f : -26.f);
        if (temporalDemo) {
            glfwSetInputMode(window.get(), GLFW_STICKY_KEYS, GLFW_TRUE);
            if (!demo.initialize(scene, assets)) throw std::runtime_error("Temporal demo geometry unavailable.");
        } else if (sceneKind == ViewerSceneKind::Shadow) {
            const auto shadowDemo = addViewerShadowDemo(scene, assets, viewerShadowDemoOrigin, shadowOptions);
            if (!shadowDemo.caster) throw std::runtime_error("Directional shadow demo geometry unavailable.");
            if (initialOptions.froxelFog.directionalLighting.enabled) fogShadowCaster = shadowDemo.caster;
            camera.setPosition(shadowDemo.cameraPosition);
            camera.setOrientation(-90.f, 0.f);
        } else if (sceneKind == ViewerSceneKind::SpotShadow) {
            const auto shadowDemo = addViewerSpotShadowDemo(scene, assets);
            if (!shadowDemo.caster) throw std::runtime_error("Spot shadow demo geometry unavailable.");
            camera.setPosition(shadowDemo.cameraPosition);
            camera.setOrientation(-90.f, 0.f);
        } else if (sceneKind == ViewerSceneKind::PointShadow) {
            const auto shadowDemo = addViewerPointShadowDemo(scene, assets);
            if (!shadowDemo.caster) throw std::runtime_error("Point shadow demo geometry unavailable.");
            camera.setPosition(shadowDemo.cameraPosition);
            camera.setOrientation(-90.f, 0.f);
        } else if (sceneKind == ViewerSceneKind::PbrGrid || sceneKind == ViewerSceneKind::LocalFog) {
            const auto grid = addViewerPbrGrid(scene, assets);
            if (!grid) throw std::runtime_error("PBR sphere grid unavailable.");
            if (sceneKind == ViewerSceneKind::LocalFog && !addViewerLocalFog(scene))
                throw std::runtime_error("Local fog demo media unavailable.");
            camera.setPosition(grid.cameraPosition);
            camera.setOrientation(-90.f, 0.f);
        } else if (sceneKind == ViewerSceneKind::Glass) {
            if (!addViewerGlassDemo(scene, assets)) throw std::runtime_error("Glass demo geometry unavailable.");
            camera.setPosition(viewerGlassCameraPosition);
            camera.setOrientation(-90.f, 0.f);
        } else if (sceneKind == ViewerSceneKind::WeightedTransparency) {
            if (!addViewerWeightedTransparencyDemo(scene, assets)) throw std::runtime_error("Weighted transparency demo geometry unavailable.");
            camera.setPosition({0.f, 0.f, 4.f});
            camera.setOrientation(-90.f, 0.f);
        } else {
            const auto* floor = createViewerFloor(scene, assets);
            if (!floor || !floor->resolvedMaterial().hasDiffuseMap()) throw std::runtime_error("Vulkan scene texture failed to load.");
            if (!addViewerBloomSample(scene, assets)) {
                if (smoke) throw std::runtime_error("Vulkan Viewer Bloom sample failed to load.");
                Logger::Warn("Viewer Bloom sample could not be created.");
            }
            scene.setEnvironmentHdrPath("resources/textures/hdr/newport_loft.hdr");
            scene.AddLight(LightType::Direction, glm::vec3(-.5f, -.8f, -.5f), glm::vec3(1.0f), 2.0f);
            const auto pointLight = addViewerPointLight(scene, assets, "Violet Point Light",
                {.6f, 1.f, -.75f}, {.8f, .6f, 1.f}, 1.f, 8.f, {2.5f, 1.55f, 4.1f});
            const auto accentLights = addViewerAccentLights(scene, assets);
            if (smoke && (!pointLight.hasEmitter() || std::any_of(accentLights.begin(), accentLights.end(),
                [](const ViewerLightEmitter& light) { return !light.hasEmitter(); }))) {
                throw std::runtime_error("Vulkan Viewer light emitter failed to load.");
            }
            // 旧七帧回归固定首帧输入，异步窗口回归由独立的模型冒烟参数驱动。
            if (smoke) scene.createModel("tests/fixtures/packed.gltf", assets);
        }

        auto& shaders = assets.getShaderLibrary();
        const auto quad = createFullscreenQuad(context);
        if (!quad) throw std::runtime_error("Vulkan viewer presentation geometry failed to initialize.");

        glfwGetFramebufferSize(window.get(), &context.windowsWidth, &context.windowsHeight);
        Renderer renderer(context, assets);
        ViewerTemporalInput temporalInput;
        std::string shownDemoLabel;
        RenderFrameOptions options = initialOptions;
        options.clearColor = (sceneKind == ViewerSceneKind::PbrGrid || sceneKind == ViewerSceneKind::LocalFog) ? glm::vec4(.023f, .026f, .031f, 1.f) : glm::vec4(.45f, .55f, .60f, 1.f);
        const PostProcessEffect effects[] = {PostProcessEffect::None, PostProcessEffect::Bloom, PostProcessEffect::RadialBlur,
            PostProcessEffect::Afterimage, PostProcessEffect::Afterimage, PostProcessEffect::Cartoon, PostProcessEffect::Ripple};
        const unsigned int smokeFrames = sizeof(effects) / sizeof(effects[0]);
        unsigned int frames = 0;
        unsigned int targetExtents = 0;
        unsigned int clearFrames = 0;
        std::tuple<std::uint32_t, std::uint32_t, SceneSampleFallback, UpscalerMode, UpscalerMode, UpscalerAvailability,
            UpscalerFallback> displayedSampleStatus{};
        glm::ivec2 shownSceneExtent{0}, shownDisplayExtent{0};
        std::optional<std::tuple<SceneFogStatus, FroxelFogFallback, FroxelDirectionalLightingStatus, std::uint32_t,
            FroxelLocalLightingStatus, std::uint32_t, FroxelTemporalStatus, glm::uvec3, std::uint32_t>> loggedFogStatus;
        bool lastFrameCleared = false;
        int lastWidth = 0, lastHeight = 0;
        double previousAnimationTime = glfwGetTime();
        while (!glfwWindowShouldClose(window.get())) {
            glfwPollEvents();
            loader.advance(scene, nullptr, &camera);
            int width = 0, height = 0;
            glfwGetFramebufferSize(window.get(), &width, &height);
            if (!context.beginFrame(width, height)) {
                glfwWaitEventsTimeout(0.05);
                continue;
            }
            const auto& backbuffer = context.backbuffer();
            ShaderHandle screenHandle(ShaderLibrary::ScreenShaderName());
            if (backbuffer.desc().format == TextureFormat::BGRA8_SRGB ||
                backbuffer.desc().format == TextureFormat::RGBA8_SRGB) {
                screenHandle.defines.push_back("SCREEN_FRAMEBUFFER_SRGB");
            }
            const auto screenShader = shaders.getPassStrict(screenHandle, ShaderPassType::Forward);
            const int displayWidth = static_cast<int>(backbuffer.width());
            const int displayHeight = static_cast<int>(backbuffer.height());
            renderer.resize(displayWidth, displayHeight);
            if (displayWidth != lastWidth || displayHeight != lastHeight) {
                lastWidth = displayWidth;
                lastHeight = displayHeight;
                ++targetExtents;
            }
            if (smoke) {
                options.effect = effects[frames];
                options.bloom.enabled = frames == 1;
                options.debugLightMarkers = frames == 1;
                options.sceneSamples = frames == 0 || frames == 5 ? 1 : (frames == 6 ? 2 : 4);
                options.display.antiAliasing = frames % 2 == 0 ? DisplayAntiAliasing::None : DisplayAntiAliasing::FXAA;
                options.display.enabled = frames != 1;
                if (fogShadowCaster && frames == 5) {
                    auto& transform = fogShadowCaster->getTransform();
                    transform.setLocalPosition(transform.localPosition() + glm::vec3(-5.f, 0.f, 0.f));
                    Logger::Info("Vulkan Viewer moved the directional fog occluder.");
                }
            }
            const auto currentAnimationTime = glfwGetTime();
            options.time = static_cast<float>(currentAnimationTime);
            scene.advanceModelPlaybacks(currentAnimationTime - previousAnimationTime);
            previousAnimationTime = currentAnimationTime;
            if (temporalDemo) options.resetMotionHistory = temporalInput.update(window.get(), demo, scene, camera, true);
            const auto frame = renderer.renderFrame(scene, camera, options);
            const auto sampleStatus = std::make_tuple(options.sceneSamples, frame.sceneSamples, frame.sceneSampleFallback,
                frame.requestedUpscaler, frame.appliedUpscaler, frame.requestedUpscalerAvailability, frame.upscalerFallback);
            const auto label = temporalDemo ? demo.playbackLabel() : sceneKind == ViewerSceneKind::Shadow ? "Directional shadows"
                : sceneKind == ViewerSceneKind::SpotShadow ? "Spot shadows"
                : sceneKind == ViewerSceneKind::PointShadow ? "Point shadows"
                : sceneKind == ViewerSceneKind::PbrGrid ? "PBR material spheres"
                : sceneKind == ViewerSceneKind::LocalFog ? "Local fog"
                : sceneKind == ViewerSceneKind::Glass ? "Glass transmission"
                : sceneKind == ViewerSceneKind::WeightedTransparency ? "Weighted transparency" : "";
            if (frame.color && (sampleStatus != displayedSampleStatus || label != shownDemoLabel ||
                frame.sceneExtent != shownSceneExtent || frame.displayExtent != shownDisplayExtent)) {
                displayedSampleStatus = sampleStatus;
                shownDemoLabel = label;
                shownSceneExtent = frame.sceneExtent;
                shownDisplayExtent = frame.displayExtent;
                auto title = "Render Engine | Vulkan | requested " + std::to_string(options.sceneSamples) +
                    "x, active " + std::to_string(frame.sceneSamples) + "x";
                if (shownSceneExtent != shownDisplayExtent) {
                    title += " | scene " + std::to_string(shownSceneExtent.x) + "x" + std::to_string(shownSceneExtent.y) +
                        " / display " + std::to_string(shownDisplayExtent.x) + "x" + std::to_string(shownDisplayExtent.y);
                }
                if (frame.dynamicResolution.enabled)
                    title += frame.dynamicResolution.gpuTimingAvailable ? " | Dynamic resolution" : " | GPU timer unavailable";
                if (frame.sceneSampleFallback != SceneSampleFallback::None)
                    title += std::string(" | ") + sceneSampleFallbackText(frame.sceneSampleFallback);
                if (options.requestsTemporalReconstruction()) {
                    title += " | ";
                    if (frame.requestedUpscaler != frame.appliedUpscaler)
                        title += std::string(upscalerModeText(frame.requestedUpscaler)) + " -> ";
                    title += upscalerModeText(frame.appliedUpscaler);
                }
                if (frame.requestedUpscalerAvailability != UpscalerAvailability::Available)
                    title += std::string(" | ") + upscalerAvailabilityText(frame.requestedUpscalerAvailability);
                if (frame.upscalerFallback != UpscalerFallback::None) title += std::string(" | ") + upscalerFallbackText(frame.upscalerFallback);
                if (!label.empty()) title += " | " + label;
                glfwSetWindowTitle(window.get(), title.c_str());
            }
            const auto presentation = presentFrame(context, frame.displayColor,
                smoke && frames == 4 ? nullptr : screenShader.get(), *quad, frame.presentationDither, frames);
            const bool cleared = presentation == Presentation::Clear;
            if (cleared) {
                ++clearFrames;
                if (!lastFrameCleared) Logger::Warn("Vulkan Viewer presented a clear frame while display output was unavailable.");
            }
            lastFrameCleared = cleared;
            if (options.froxelFog.measureGpu && frame.color) {
                const auto& timings = frame.froxelFog.gpu;
                for (std::size_t index = 0; index < timings.stages.size(); ++index) {
                    if (const auto& sample = timings.stages[index]) {
                        Logger::Info(std::string("Vulkan Viewer fog GPU ") + froxelGpuStageText(static_cast<FroxelGpuStage>(index)) +
                            "=" + std::to_string(sample->milliseconds) + " ms, age=" + std::to_string(sample->framesAgo));
                    }
                }
            }
            if (options.display.enabled && options.display.autoExposure.enabled && frame.displayColor)
                Logger::Info(std::string("Vulkan Viewer exposure: ") + exposureStatusText(frame.exposure));
            if (options.display.enabled && options.display.grade.enabled && frame.displayColor)
                Logger::Info(std::string("Vulkan Viewer scene grade: ") + sceneGradeStatusText(frame.sceneGrade));
            if (options.depthOfField.enabled && frame.displayColor)
                Logger::Info(std::string("Vulkan Viewer depth of field: ") + depthOfFieldStatusText(frame.depthOfField));
            if (options.display.lens.enabled && frame.displayColor)
                Logger::Info(frame.displayLensApplied ? "Vulkan Viewer display lens active" : "Vulkan Viewer display lens bypassed");
            const auto fogStatus = std::tuple(frame.sceneFog, frame.froxelFog.fallback, frame.froxelFog.directionalLighting,
                frame.froxelFog.directionalShadowProjections, frame.froxelFog.localLighting, frame.froxelFog.localShadowProjections,
                frame.froxelFog.temporal, frame.froxelFog.extent, frame.transparentFogDraws);
            if ((options.analyticFog.enabled || options.froxelFog.enabled) && frame.color && fogStatus != loggedFogStatus) {
                loggedFogStatus = fogStatus;
                auto label = std::string("Vulkan Viewer scene fog: ") + sceneFogStatusText(frame.sceneFog);
                if (frame.froxelFog.fallback != FroxelFogFallback::None) label += std::string(", ") + froxelFogFallbackText(frame.froxelFog.fallback);
                if (frame.sceneFog == SceneFogStatus::Froxel) {
                    const auto grid = frame.froxelFog.extent;
                    label += ", grid=" + std::to_string(grid.x) + "x" + std::to_string(grid.y) + "x" + std::to_string(grid.z) +
                        ", image bytes=" + std::to_string(frame.froxelFog.imageBytes) +
                        ", local media=" + std::to_string(frame.froxelFog.localMediaCount) +
                        ", tile references=" + std::to_string(frame.froxelFog.localTileReferences);
                    if (options.froxelFog.directionalLighting.enabled)
                        label += std::string(", ") + froxelDirectionalLightingText(frame.froxelFog.directionalLighting) +
                            ", shadow projections=" + std::to_string(frame.froxelFog.directionalShadowProjections);
                    if (options.froxelFog.localLighting.enabled)
                        label += std::string(", ") + froxelLocalLightingText(frame.froxelFog.localLighting);
                    if (frame.froxelFog.localShadowProjections)
                        label += ", local shadow projections=" + std::to_string(frame.froxelFog.localShadowProjections);
                    if (frame.froxelFog.temporal != FroxelTemporalStatus::Disabled)
                        label += std::string(", ") + froxelTemporalStatusText(frame.froxelFog.temporal);
                }
                if (frame.transparentFogDraws) label += ", fogged transparent draws=" + std::to_string(frame.transparentFogDraws);
                Logger::Info(label);
            }
            if (options.screenSpaceReflection.measureTrace) {
                const auto counts = renderer.readLastScreenSpaceReflectionMetrics();
                if (!counts) Logger::Info("Vulkan Viewer SSR measurement unavailable for this frame.");
                else if (!counts->eligiblePixels()) Logger::Info("Vulkan Viewer SSR sample has no eligible opaque pixels.");
                else Logger::Info("Vulkan Viewer SSR hit rate=" +
                    std::to_string(100.0 * counts->hitPixels / counts->eligiblePixels()) + "% (" +
                    std::to_string(counts->hitPixels) + "/" + std::to_string(counts->eligiblePixels()) + ")" +
                    (frame.screenSpaceReflectionApplied ? ", probe fallback=" : ", trace misses=") +
                    std::to_string(counts->missedPixels) + ".");
                options.screenSpaceReflection.measureTrace = false;
            }
            if (smoke) {
                const bool expectClear = frames == 1 || frames == 4;
                const bool temporal = options.requestsTemporalReconstruction();
                const bool backgroundOnly = options.effect == PostProcessEffect::None ||
                    (temporal && options.effect == PostProcessEffect::Afterimage);
                const bool hasExpectedHdr = frame.color && (backgroundOnly || frame.hdrResourceName.rfind("post.", 0) == 0);
                const bool hasExpectedDisplay = frames == 1 ? !frame.displayColor :
                    frame.displayColor && frame.displayColor->width() == backbuffer.width() &&
                    frame.displayColor->height() == backbuffer.height();
                const glm::ivec2 expectedDisplay{displayWidth, displayHeight};
                const glm::ivec2 expectedScene{
                    (std::max)(1, int(std::round(displayWidth * double(options.renderScale)))),
                    (std::max)(1, int(std::round(displayHeight * double(options.renderScale))))};
                const auto requestedUpscaler = options.requestedUpscaler();
                const auto expectedAvailability = renderer.upscalerAvailability(requestedUpscaler);
                const bool usesNativeFallback = expectedAvailability != UpscalerAvailability::Available ||
                    ((requestedUpscaler == UpscalerMode::Taau || isExternalUpscaler(requestedUpscaler)) && expectedScene == expectedDisplay);
                const auto expectedUpscaler = usesNativeFallback ? UpscalerMode::NativeTaa : requestedUpscaler;
                const bool expectedReconstruction = frame.requestedUpscaler == requestedUpscaler &&
                    frame.requestedUpscalerAvailability == expectedAvailability && frame.appliedUpscaler == expectedUpscaler &&
                    (!temporal || frame.sceneSamples == 1);
                if (!hasExpectedHdr || !hasExpectedDisplay || !expectedReconstruction || cleared != expectClear ||
                    frame.sceneExtent != expectedScene || frame.displayExtent != expectedDisplay) {
                    throw std::runtime_error("Vulkan smoke frame " + std::to_string(frames) +
                        " has invalid HDR, display size, or fallback status. HDR resource=" + frame.hdrResourceName + ", allocation=" +
                        (frame.color ? frame.color->desc().debugName : "none") + ", HDR check=" + std::to_string(hasExpectedHdr) +
                        ", display check=" + std::to_string(hasExpectedDisplay) + ", clear=" + std::to_string(cleared));
                }
                if (temporal && frames == 0) {
                    Logger::Info(std::string("Vulkan Viewer upscaler: ") + upscalerModeText(frame.requestedUpscaler) + " -> " +
                        upscalerModeText(frame.appliedUpscaler) + " (" + upscalerAvailabilityText(frame.requestedUpscalerAvailability) + ")");
                }
                if (frames == 0 && options.screenSpaceAo.enabled) {
                    const auto* half = frame.ambientOcclusionHalf;
                    Logger::Info(half && frame.appliedScreenSpaceAo ? std::string("Vulkan Viewer ") +
                        screenSpaceAoAlgorithmText(*frame.appliedScreenSpaceAo) + " active. half=" + std::to_string(half->width()) + "x" +
                        std::to_string(half->height()) : "Vulkan Viewer screen-space AO unavailable for the current scene.");
                }
                if (frames == 0 && options.exportDepthHierarchy) {
                    const auto* hierarchy = frame.sceneDepthHierarchy;
                    Logger::Info(hierarchy ? "Vulkan Viewer Hi-Z active. levels=" + std::to_string(textureMipCount(hierarchy->desc()))
                        : "Vulkan Viewer Hi-Z unavailable for the current scene.");
                }
                if (frames == 0 && sceneKind == ViewerSceneKind::Glass && frame.sceneSamples == 1) {
                    if (frame.transparentTransmissionDraws != 2)
                        throw std::runtime_error("Glass demo did not draw both transmitting panes.");
                    Logger::Info("Vulkan Viewer glass transmission. draws=" + std::to_string(frame.transparentTransmissionDraws));
                }
                if (frames == 0 && sceneKind == ViewerSceneKind::WeightedTransparency) {
                    const auto expectedDraws = frame.sceneSamples == 1 && context.supportsColorAttachmentBlend(TextureFormat::RGBA32_Float)
                        ? viewerWeightedLayerCount : 0u;
                    if (frame.weightedTransparencyDraws != expectedDraws)
                        throw std::runtime_error("Unexpected Vulkan Viewer weighted transparency draw count.");
                    Logger::Info("Vulkan Viewer weighted transparency. draws=" + std::to_string(frame.weightedTransparencyDraws));
                }
                if (frames == 0 && options.screenSpaceReflection.exportTrace) {
                    const auto* trace = frame.screenSpaceReflectionTrace;
                    Logger::Info(trace ? "Vulkan Viewer SSR trace active. extent=" + std::to_string(trace->width()) + "x" +
                        std::to_string(trace->height()) : "Vulkan Viewer SSR trace unavailable for the current scene.");
                }
                if (frames == 0 && options.screenSpaceReflection.enabled) {
                    Logger::Info(frame.screenSpaceReflectionApplied ? "Vulkan Viewer SSR composition active." :
                        "Vulkan Viewer SSR composition unavailable. Using probe lighting.");
                }
                if (frames == 1 && options.screenSpaceReflection.exportTrace) {
                    Logger::Info("Vulkan Viewer HDR resource=" + frame.hdrResourceName + ", allocation=" + frame.color->desc().debugName);
                }
                if (frames == 0 && options.localLighting.mode == LocalLightingMode::Clustered) {
                    const auto& lights = frame.localLights;
                    const auto counts = renderer.readLastClusterLightMetrics();
                    Logger::Info(std::string("Vulkan Viewer local lights: ") +
                        (lights.applied == LocalLightingMode::Clustered ? "clustered" : "fixed") +
                        ", draws=" + std::to_string(lights.clusteredDraws) + ", capacity=" + std::to_string(lights.indexCapacity) +
                        (counts ? ", requested=" + std::to_string(counts->requestedIndices) +
                            ", overflow=" + std::to_string(counts->overflowIndices) : ", counts unavailable") +
                        ", shadow tiles=" + std::to_string(frame.localShadows.renderedTiles + frame.localShadows.reusedTiles));
                }
            }
            ++frames;
            if (loader.presented(renderer.getRenderStats(), !cleared)) break;
            if (smoke && frames == 2) glfwSetWindowSize(window.get(), 640, 360);
            if (smoke && frames == 5) glfwSetWindowSize(window.get(), 481, 321);
            if (smoke && frames == smokeFrames) break;
            if (glfwGetKey(window.get(), GLFW_KEY_ESCAPE) == GLFW_PRESS) break;
        }
        loader.close();
        context.waitIdle();
        if (!loader.succeeded() || context.validationErrors() || (smoke && (frames != smokeFrames || targetExtents != 3 || clearFrames != 2))) {
            throw std::runtime_error("Vulkan validation or resize smoke test failed.");
        }
        Logger::Info("Vulkan frames presented. frames=" + std::to_string(frames) +
            ", render target sizes=" + std::to_string(targetExtents) + ", clear frames=" + std::to_string(clearFrames));
        return 0;
    }
    catch (const std::exception& error) {
        Logger::Error(error.what());
        return 1;
    }
}
