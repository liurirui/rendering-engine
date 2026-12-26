#include "ViewerSession.h"
#include "ViewerProjects.h"
#include "ViewerProjectReplay.h"
#include "ViewerClockSmoke.h"
#include "VulkanWorkbenchUi.h"
#include "VulkanWorkbenchSmoke.h"

#include <Engine/Assets/AssetManager.h>
#include <Engine/Base/Camera.h>
#include <Engine/Base/Logger.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Renderer/FullscreenQuad.h>
#include <Engine/Renderer/Renderer.h>
#include <Editor/EditorUI.h>
#include "ViewerStyle.h"
#include <imgui.h>

#include <RHI/Shader.h>
#include <RHI/Vulkan/VulkanRenderContext.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include "ViewerWindowInput.h"
#include "ViewerWindowPresentation.h"
#include "ViewerWindowRecovery.h"
#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <tuple>

namespace {
using namespace realtimerenderingengine;

enum class Presentation { Scene, Clear };

const char* presentModeLabel(VkPresentModeKHR mode) {
    switch (mode) {
    case VK_PRESENT_MODE_IMMEDIATE_KHR: return "Immediate";
    case VK_PRESENT_MODE_MAILBOX_KHR: return "Mailbox";
    case VK_PRESENT_MODE_FIFO_KHR: return "FIFO";
    default: return "Unknown";
    }
}

class AcquiredFrame {
public:
    explicit AcquiredFrame(VulkanRenderContext& context) : context_(context) {}
    AcquiredFrame(const AcquiredFrame&) = delete;
    AcquiredFrame& operator=(const AcquiredFrame&) = delete;
    ~AcquiredFrame() {
        if (presentAttempted_) return;
        // 屏幕合成前失败时也需要消费获取信号量。发生提交错误时由设备退出路径回收。
        try {
            finish();
        } catch (const std::exception& error) {
            Logger::Error(std::string("Vulkan could not finish the acquired frame: ") + error.what());
        }
    }
    bool finish() {
        presentAttempted_ = true;
        return context_.present();
    }
private:
    VulkanRenderContext& context_;
    bool presentAttempted_ = false;
};

Presentation recordPresentation(VulkanRenderContext& context, const Texture2D* color, Shader* shader, const Geometry& quad,
    bool dither, std::uint32_t frameIndex, const WorkspaceRect& pixels) {
    FrameBufferInfo screen;
    ColorAttachment attachment;
    attachment.texture = &context.backbuffer();
    attachment.clearColor = glm::vec4(0.0f);
    screen.colorAttachments.push_back(attachment);

    // 先定义整个交换链的背景，局部合成沿用后端已有的负高度视口和剪裁。
    if (pixels.size != glm::ivec2(context.backbuffer().width(), context.backbuffer().height())) {
        if (!context.beginRendering(screen)) throw std::runtime_error("Vulkan cannot clear the window background.");
        context.endRendering();
        screen.area = {pixels.origin.x, pixels.origin.y, pixels.size.x, pixels.size.y};
    }
    Presentation content = Presentation::Clear;
    if (color && shader && context.transitionTexture(*color, TextureAccess::ShaderSample, {}) &&
        context.beginRendering(screen)) {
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
            if (context.checkErrors("present color")) content = Presentation::Scene;
        }
        catch (const std::runtime_error& error) {
            Logger::Warn(std::string("Vulkan presentation draw failed. ") + error.what());
        }
        context.endRendering();
    }
    if (content == Presentation::Clear) {
        if (!context.beginRendering(screen)) throw std::runtime_error("Vulkan cannot clear the acquired image.");
        context.endRendering();
    }
    return content;
}

bool recordWorkbench(VulkanRenderContext& context, VulkanWorkbenchUi& workbench) {
    FrameBufferInfo overlay;
    ColorAttachment attachment;
    attachment.texture = &context.backbuffer();
    attachment.action = AttachmentAction::Load;
    attachment.clearColor = glm::vec4(0.f);
    overlay.colorAttachments.push_back(attachment);
    if (!context.beginRendering(overlay)) throw std::runtime_error("Vulkan cannot begin workbench rendering.");
    bool drawn;
    try {
        drawn = workbench.render(context);
    } catch (...) {
        context.endRendering();
        throw;
    }
    context.endRendering();
    return drawn;
}
} // 匿名命名空间结束

int runVulkanViewer(const std::string& rootPath, bool validation, bool smoke, const RenderFrameOptions& initialOptions,
    ViewerSceneKind sceneKind, const ViewerShadowOptions& shadowOptions, const ViewerImportOptions& imports,
    bool clockSmoke, bool noUi, ViewerWorkbenchSmoke uiSmoke, bool windowRecovery, ViewerPresentationSettings windowOptions,
    const ViewerWindowReplay& replay, const std::filesystem::path& projectPath) {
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

        const auto quad = createFullscreenQuad(context);
        if (!quad) throw std::runtime_error("Vulkan viewer presentation geometry failed to initialize.");
        glfwGetFramebufferSize(window.get(), &context.windowsWidth, &context.windowsHeight);
        ViewerProjects projects(context, rootPath, smoke ? ViewerLegacyScene::VulkanSmoke : ViewerLegacyScene::Vulkan,
            shadowOptions, sceneKind, imports, projectPath);
        ViewerWindowInput windowInput(window.get());
        VulkanWorkbenchUi workbench;
        Workspace workspace;
        EditorUI editor;
        if (replay.dpiReplay) editor.setFacePicking(true);
        RenderFrameOptions options = initialOptions;
        const auto prepareProject = [&](const ViewerProject* replaced) {
            auto& session = projects.current().session;
            prepareViewerProjectFrame(session, sceneKind, options, replay.tick, replaced);
            session.document().effects().bind(options);
            windowInput.bind(session);
            editor.selectNode(session.scene(), session.initialSelection(), session.sceneEntry().kind == ViewerSceneKind::PbrGrid);
        };
        prepareProject(nullptr);
        const bool showUi = !noUi && !smoke && (!imports.smoke || imports.keepWorkbenchInSmoke);
        if (showUi) glfwSetWindowSize(window.get(), 1280, 720);
        if (showUi && !workbench.initialize(window.get())) throw std::runtime_error("Could not initialize Vulkan workbench input.");
        ViewerStyle style;
        const bool snapshot = !replay.snapshot.empty();
        if (snapshot) {
            context.enableWindowReadback();
            if (showUi) ImGui::GetIO().IniFilename = nullptr;
        }
        bool snapshotWritten = false;
        std::optional<VulkanWorkbenchSmoke> workbenchSmoke;
        if (uiSmoke != ViewerWorkbenchSmoke::None) {
            ImGui::GetIO().IniFilename = nullptr;
            workbenchSmoke.emplace(context, projects.current().assets, uiSmoke);
        }
        std::optional<ViewerWindowRecovery> recovery;
        if (windowRecovery) {
            context.enableWindowReadback();
            recovery.emplace(window.get(), std::filesystem::u8path(rootPath) / "logs/viewer-recovery/vk", true);
        }
        std::optional<ViewerProjectReplay> projectReplay;
        if (!replay.projectTrace.empty()) {
            context.enableWindowReadback();
            projectReplay.emplace(window.get(), replay.projectTrace / "vk", replay.dpiReplay);
        }
        ViewerClockSmoke clockTest(clockSmoke);
        std::optional<ProjectAction> projectAction;
        std::string shownDemoLabel;
        const PostProcessEffect effects[] = {PostProcessEffect::None, PostProcessEffect::None, PostProcessEffect::RadialBlur,
            PostProcessEffect::Afterimage, PostProcessEffect::Afterimage, PostProcessEffect::RadialBlur, PostProcessEffect::Ripple};
        const unsigned int smokeFrames = sizeof(effects) / sizeof(effects[0]);
        unsigned int frames = 0;
        unsigned int targetExtents = 0;
        unsigned int clearFrames = 0;
        bool uiSmokePassed = false;
        ViewerCadence cadence;
        bool recoveryPassed = false;
        if (recovery || workbenchSmoke) workspace.activate(WorkspacePanel::Rendering);
        const auto workspaceFile = showUi
            ? openViewerWorkspace(workspace, replay, clockSmoke || imports.smoke || windowRecovery || workbenchSmoke)
            : std::filesystem::path{};
        bool projectReplayPassed = false;
        std::tuple<std::uint32_t, std::uint32_t, SceneSampleFallback, UpscalerMode, UpscalerMode, UpscalerAvailability,
            UpscalerFallback> displayedSampleStatus{};
        glm::ivec2 shownSceneExtent{0}, shownDisplayExtent{0};
        std::optional<std::tuple<SceneFogStatus, FroxelFogFallback, FroxelDirectionalLightingStatus, std::uint32_t,
            FroxelLocalLightingStatus, std::uint32_t, FroxelTemporalStatus, glm::uvec3, std::uint32_t>> loggedFogStatus;
        bool lastFrameCleared = false;
        int lastWidth = 0, lastHeight = 0;
        while (true) {
            const auto frameStart = glfwGetTime();
            glfwPollEvents();
            if (!showUi && windowInput.closeWithoutUi()) glfwSetWindowShouldClose(window.get(), GLFW_TRUE);
            if (glfwWindowShouldClose(window.get()) && !projectAction) {
                if (!showUi) break;
                glfwSetWindowShouldClose(window.get(), GLFW_FALSE);
                if (glfwGetWindowAttrib(window.get(), GLFW_ICONIFIED) == GLFW_TRUE) glfwRestoreWindow(window.get());
                projectAction = ProjectAction{ProjectActionKind::Close, projects.current().session.scene().getInstanceId(), {}};
            }
            // 文档候选可能独立上传资源，先结清上一个窗口帧，再获取当前帧。
            if (projectAction) {
                auto update = projects.apply(*projectAction);
                projectAction.reset();
                if (update.closeWindow) break;
                if (update.previous) {
                    prepareProject(update.previous.get());
                    update.previous->session.close();
                    context.waitIdle();
                }
            }
            auto& project = projects.current();
            auto& assets = project.assets;
            auto& renderer = project.renderer;
            auto& session = project.session;
            auto& scene = session.scene();
            auto& loader = session.modelImport();
            int width = 0, height = 0;
            glfwGetFramebufferSize(window.get(), &width, &height);
            if (glfwGetWindowAttrib(window.get(), GLFW_ICONIFIED) || width <= 0 || height <= 0) {
                windowInput.suspend();
                cadence = {};
                session.suspendFrame();
                if (recovery) recovery->observeMinimizedWindow();
                glfwWaitEventsTimeout(0.05);
                continue;
            }
            if (projectReplay) projectReplay->beforeImports(session);
            session.pollImports(options);
            context.setVSync(windowOptions.vsync);
            if (!context.beginFrame(width, height)) {
                windowInput.suspend();
                cadence = {};
                session.suspendFrame();
                glfwWaitEventsTimeout(0.05);
                continue;
            }
            AcquiredFrame acquired(context);
            const float uiScale = projectReplay ? projectReplay->uiScale() :
                (recovery || workbenchSmoke || !showUi ? 1.f : viewerWindowScale(window.get()));
            if (showUi) {
                windowInput.beforeUiFrame();
                workbench.beginFrame(context, style.prepare(uiScale));
            }
            if (workbenchSmoke) workbenchSmoke->checkCaptureAvailability();
            const auto& backbuffer = context.backbuffer();
            ShaderHandle screenHandle(ShaderLibrary::ScreenShaderName());
            if (backbuffer.desc().format == TextureFormat::BGRA8_SRGB ||
                backbuffer.desc().format == TextureFormat::RGBA8_SRGB) {
                screenHandle.defines.push_back("SCREEN_FRAMEBUFFER_SRGB");
            }
            const auto screenShader = assets.getShaderLibrary().getPassStrict(screenHandle, ShaderPassType::Forward);
            const int displayWidth = static_cast<int>(backbuffer.width());
            const int displayHeight = static_cast<int>(backbuffer.height());
            auto windowStatus = viewerWindowStatus(window.get(), "Vulkan", presentModeLabel(context.windowPresentMode()),
                displayWidth, displayHeight);
            windowStatus.presentationFps = cadence.fps;
            windowStatus.uiScale = uiScale;
            auto layout = workspace.layout(windowStatus, showUi);
            WorkbenchActions actions;
            if (showUi) {
                const auto* previous = windowInput.previous(layout, session, options.viewId);
                actions = windowInput.route(previous, editor.dragging(session.document()));
                layout = windowInput.interact(session, editor, workspace, windowStatus, options.viewId, actions);
            }
            const auto input = windowInput.sample(session.isTemporalDemo(), showUi ? &actions : nullptr);
            renderer.resize(layout.pixels.size.x, layout.pixels.size.y);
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
                auto* fogShadowCaster = initialOptions.froxelFog.directionalLighting.enabled ?
                    session.directionalShadowCaster() : nullptr;
                if (fogShadowCaster && frames == 5) {
                    auto& transform = fogShadowCaster->getTransform();
                    transform.setLocalPosition(transform.localPosition() + glm::vec3(-5.f, 0.f, 0.f));
                    Logger::Info("Vulkan Viewer moved the directional fog occluder.");
                }
            }
            if (!replay.tick) {
                const auto time = recovery ? recovery->frameTime() :
                    (projectReplay ? projectReplay->frameTime() : clockTest.frameTime(glfwGetTime(), session));
                session.advanceFrame(time, input, options);
            }
            const auto meshRevision = scene.meshEditRevision();
            const auto frame = renderer.renderFrame(scene, session.camera(), options);
            options.resetMotionHistory = false;
            const auto sampleStatus = std::make_tuple(options.sceneSamples, frame.sceneSamples, frame.sceneSampleFallback,
                frame.requestedUpscaler, frame.appliedUpscaler, frame.requestedUpscalerAvailability, frame.upscalerFallback);
            const auto label = session.sceneLabel();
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
            const bool missingDisplay = (smoke && frames == 4) || (workbenchSmoke && frames == 1);
            const bool froxel = showUi && frame.froxelDebugColor;
            const auto* display = froxel ? frame.froxelDebugColor : frame.displayColor;
            const bool usable = !missingDisplay && frame.displayExtent == layout.pixels.size;
            const auto presentation = recordPresentation(context, display, usable ? screenShader.get() : nullptr,
                *quad, frame.presentationDither && !froxel, frames, layout.pixels);
            bool uiDrawn = false;
            EditorPresentation state;
            state.layout = layout;
            if (showUi) {
                if (presentation == Presentation::Scene) {
                    state.content = froxel ? EditorDisplayContent::FroxelSlice :
                        frame.exposure == ExposureStatus::DisplayDiagnostic ? EditorDisplayContent::TemporalDiagnostic :
                        EditorDisplayContent::Scene;
                    state.dither = frame.presentationDither && !froxel;
                }
                ModelImportAction action{loader.status(), loader.busy(), loader.retryable()};
                const MaterialTextureAction textureAction{"Change Floor Texture", session.floorTarget()};
                EditorWindowControls windowControls{windowOptions, windowStatus};
                auto controls = projects.interaction();
                editor.draw(renderer, scene, assets, frame, state, options, action,
                    session.document(), session.textures(), textureAction, &windowControls, &controls, &workspace);
                windowInput.applyCameraActions(session, editor, workspace, layout, options, windowControls.resetCamera);
                projectAction = std::move(controls.action);
                if (action.cancel) loader.cancel();
                else if (!action.selectedPath.empty()) loader.start(scene, std::move(action.selectedPath));
                else if (action.retry) loader.retry(scene);
                if (workbenchSmoke) workbenchSmoke->afterEditorDraw(frames);
                if (recovery) recovery->afterEditorDraw();
                if (projectReplay) projectReplay->afterEditorDraw(session, frame, windowStatus,
                    options.renderScale, editor.selectedNodeId(), editor.selectedFace(), workspace);
                uiDrawn = recordWorkbench(context, workbench);
            }
            if (workbenchSmoke) workbenchSmoke->recordWindowPixels(frames);
            const auto windowAttachment = context.windowAttachment();
            const bool recoveryReadback = recovery && windowAttachment.readbackSupported;
            const bool projectReadback = projectReplay && projectReplay->wantsPixels() && windowAttachment.readbackSupported;
            if (snapshot && !windowAttachment.readbackSupported)
                throw std::runtime_error("Vulkan Viewer snapshot requires window transfer readback.");
            if ((recoveryReadback || snapshot || projectReadback) && !context.recordWindowReadback())
                throw std::runtime_error("Vulkan recovery could not record a window readback.");
            const bool presented = acquired.finish();
            if (presented) cadence.presented(glfwGetTime());
            else cadence = {};
            windowInput.presented({layout, scene.getInstanceId(), options.viewId, frame.view,
                presented && uiDrawn ? state.content : EditorDisplayContent::None, frame.displayLensRemapsCoordinates, meshRevision});
            const bool cleared = presentation == Presentation::Clear;
            if (cleared) {
                ++clearFrames;
                if (!lastFrameCleared) Logger::Warn("Vulkan Viewer presented a clear frame while display output was unavailable.");
            }
            lastFrameCleared = cleared;
            if (projectReplay) {
                const auto pixels = projectReadback ? context.takeWindowReadback() : std::nullopt;
                if (cleared || !uiDrawn || (projectReadback && !pixels))
                    throw std::runtime_error("Vulkan project replay did not present the expected frame.");
                projectReplayPassed = projectReplay->afterPresent(windowStatus, pixels ? &pixels->rgb : nullptr);
                if (projectReplayPassed) {
                    ++frames;
                    break;
                }
            }
            if (snapshot) {
                const auto pixels = context.takeWindowReadback();
                if (cleared || !pixels || (showUi && !uiDrawn))
                    throw std::runtime_error("Vulkan Viewer snapshot did not present the expected frame.");
                writeViewerWindowSnapshot(replay.snapshot,
                    {static_cast<int>(pixels->width), static_cast<int>(pixels->height)}, pixels->rgb);
                Logger::Info(std::string("Vulkan Viewer snapshot. scene=") + session.sceneEntry().id +
                    ", seconds=" + std::to_string(options.time) + ", path=" + replay.snapshot.u8string());
                snapshotWritten = true;
                ++frames;
                break;
            }
            if (workbenchSmoke)
                uiSmokePassed = workbenchSmoke->afterPresent(frames, cleared, uiDrawn, options, frame, session, assets);
            if (recovery) {
                const auto pixels = recoveryReadback ? context.takeWindowReadback() : std::nullopt;
                if (cleared || !uiDrawn || (recoveryReadback && !pixels))
                    throw std::runtime_error("Vulkan recovery lost a visible window frame.");
                const auto modes = context.windowPresentModes();
                auto expectedMode = VK_PRESENT_MODE_FIFO_KHR;
                if (recovery->frame() >= 3) {
                    for (const auto preferred : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR}) {
                        if (std::find(modes.begin(), modes.end(), preferred) == modes.end()) continue;
                        expectedMode = preferred;
                        break;
                    }
                }
                if (recovery->frame() == 2) context.requestWindowImageCount(recovery->originalSwapchainImages() + 1);
                if (recovery->frame() == 3) context.requestWindowImageCount(0);
                recoveryPassed = recovery->afterPresent(windowStatus, options.time, windowOptions.vsync,
                    presentModeLabel(expectedMode), pixels ? &pixels->rgb : nullptr,
                    {windowAttachment.imageCount, windowAttachment.minimumImages, windowAttachment.maximumImages});
            }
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
                const bool backgroundOnly = !options.bloom.enabled && (options.effect == PostProcessEffect::None ||
                    (temporal && options.effect == PostProcessEffect::Afterimage));
                const bool hasExpectedHdr = frame.color && (backgroundOnly || frame.hdrResourceName.rfind("post.", 0) == 0);
                const bool hasExpectedDisplay = frames == 1 ? !frame.displayColor :
                    frame.displayColor && frame.displayColor->width() == backbuffer.width() &&
                    frame.displayColor->height() == backbuffer.height();
                const glm::ivec2 expectedDisplay{displayWidth, displayHeight};
                const glm::ivec2 expectedScene{
                    (std::max)(1, int(std::round(displayWidth * double(options.renderScale)))),
                    (std::max)(1, int(std::round(displayHeight * double(options.renderScale))))};
                const auto requestedUpscaler = options.upscaler;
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
            if (uiSmokePassed || recoveryPassed) break;
            if (clockTest.presented(session, options.time, !cleared, frameStart)) break;
            if (loader.presented(renderer.getRenderStats(), !cleared)) break;
            if (smoke && frames == 2) glfwSetWindowSize(window.get(), 640, 360);
            if (smoke && frames == 5) glfwSetWindowSize(window.get(), 481, 321);
            if (smoke && frames == smokeFrames) break;
            limitViewerFrameRate(frameStart, windowOptions.frameLimit);
        }
        auto& session = projects.current().session;
        session.close();
        context.waitIdle();
        saveViewerWorkspace(workspace, workspaceFile);
        workbench.shutdown();
        if (!session.modelImport().succeeded() || !clockTest.succeeded() || (workbenchSmoke && !uiSmokePassed) ||
            (recovery && !recoveryPassed) || (snapshot && !snapshotWritten) ||
            (projectReplay && !projectReplayPassed) || context.validationErrors() ||
            (smoke && (frames != smokeFrames || targetExtents != 3 || clearFrames != 2))) {
            throw std::runtime_error("Vulkan validation or resize smoke test failed.");
        }
        Logger::Info("Vulkan frames presented. frames=" + std::to_string(frames) +
            ", render target sizes=" + std::to_string(targetExtents) + ", clear frames=" + std::to_string(clearFrames));
        return workbenchSmoke && workbenchSmoke->captureUnavailable() ? viewerDiagnosticUnavailable : 0;
    }
    catch (const std::exception& error) {
        Logger::Error(error.what());
        return 1;
    }
}
