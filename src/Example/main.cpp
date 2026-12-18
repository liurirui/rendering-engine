#include "ViewerSession.h"
#include "ViewerProjects.h"
#include "ViewerProjectReplay.h"
#include "ViewerClockSmoke.h"
#include "OpenGLPresentation.h"
#include "OpenGLWorkbenchUi.h"
#include "OpenGLGraphViewer.h"

#include <glad.h>
#include <glfw3.h>
#include "ViewerWindowInput.h"
#include "ViewerLightingReplay.h"
#include "ViewerWindowPresentation.h"
#include "ViewerWindowRecovery.h"

#include <glm/glm.hpp>

#include <Engine/Scene/Scene.h>
#include <Engine/Base/Camera.h>
#include <Engine/RHI/OpenGL/OpenGLRenderContext.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Renderer/FullscreenQuad.h>
#include <Engine/Assets/AssetManager.h>
#include <Engine/Base/Logger.h>
#include <RHI/Shader.h>
#include <Editor/EditorUI.h>
#include "ViewerStyle.h"
#include <imgui.h>

#include <algorithm>
#include <charconv>
#include <iterator>
#include <cmath>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

#include <windows.h>
#include <psapi.h>
#include <shellapi.h>

#if defined(_MSC_VER) && (_MSC_VER >= 1900) && !defined(IMGUI_DISABLE_WIN32_FUNCTIONS)
#pragma comment(lib, "legacy_stdio_definitions")
#endif

#include <Application/ViewerProfiler.h>
#include <Application/ViewerMemory.h>

using namespace realtimerenderingengine;

#ifdef RENDER_ENGINE_VULKAN
int runVulkanViewer(const std::string& rootPath, bool validation, bool smoke, const RenderFrameOptions& initialOptions,
    ViewerSceneKind sceneKind, const ViewerShadowOptions& shadowOptions, const ViewerImportOptions& imports,
    bool clockSmoke, bool noUi, ViewerWorkbenchSmoke uiSmoke, bool windowRecovery, ViewerPresentationSettings windowOptions,
    const ViewerWindowReplay& replay, const std::filesystem::path& projectPath);
#endif

static int runOpenGLViewer(const std::string& rootPath, RenderFrameOptions& frameOptions, ViewerSceneKind sceneKind,
    const ViewerShadowOptions& shadowOptions, const ViewerImportOptions& imports, bool clockSmoke, bool noUi,
    bool windowRecovery, ViewerPresentationSettings windowOptions, const ViewerWindowReplay& replay,
    const std::filesystem::path& projectPath);

// 初始窗口尺寸
const unsigned int SRC_WIDTH = 800;
const unsigned int SRC_HEIGHT = 600;

static bool directoryExists(const std::string& path)
{
    DWORD attributes = GetFileAttributesA(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

static std::optional<ProcessMemory> processMemory() {
    PROCESS_MEMORY_COUNTERS_EX info{};
    info.cb = sizeof(info);
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&info), sizeof(info)))
        return {};
    return ProcessMemory{info.WorkingSetSize, info.PrivateUsage};
}

static std::string findProjectRoot()
{
    char currentDir[MAX_PATH] = {};
    GetCurrentDirectoryA(MAX_PATH, currentDir);
    std::string path = currentDir;
    std::replace(path.begin(), path.end(), '\\', '/');

    for (int i = 0; i < 8; ++i) {
        if (directoryExists(path + "/resources")) {
            return path;
        }
        size_t slash = path.find_last_of('/');
        if (slash == std::string::npos) {
            break;
        }
        path = path.substr(0, slash);
    }

    return ".";
}

static void glfw_error_callback(int error, const char* description)
{
    Logger::Error(std::string("GLFW Error ") + std::to_string(error) + ": " + description);
}


static void APIENTRY opengl_debug_message_callback(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar* message, const void* userParam)
{
    if (severity == GL_DEBUG_SEVERITY_NOTIFICATION) {
        return;
    }

    std::string level = severity == GL_DEBUG_SEVERITY_HIGH ? "HIGH" :
        severity == GL_DEBUG_SEVERITY_MEDIUM ? "MEDIUM" :
        severity == GL_DEBUG_SEVERITY_LOW ? "LOW" : "UNKNOWN";

    Logger::Warn("OpenGL debug message. severity=" + level +
        ", source=" + std::to_string(source) +
        ", type=" + std::to_string(type) +
        ", id=" + std::to_string(id) +
        ", message=" + std::string(message, length));
}

static std::optional<float> positiveArgument(const std::string& value) {
    std::istringstream input(value);
    float number = 0.f;
    if ((input >> number) && input.eof() && std::isfinite(number) && number > 0.f) return number;
    return {};
}

static void applyRenderValue(const std::string& argument, RenderFrameOptions& frameOptions,
    std::optional<UpscalerMode>& explicitUpscaler) {
    const auto separator = argument.find('=');
    if (separator == std::string::npos) return;
    const auto name = argument.substr(0, separator);
    const auto value = argument.substr(separator + 1);
    if (name == "--upscaler") {
        const char* names[] = {"spatial", "taa", "taau", "fsr", "dlss", "xess"};
        const auto match = std::find(std::begin(names), std::end(names), value);
        if (match == std::end(names)) Logger::Warn("Unknown upscaler: " + value);
        else explicitUpscaler = static_cast<UpscalerMode>(match - std::begin(names));
    }
    else if (name == "--taa-debug") {
        const char* names[] = {"final", "jitter", "velocity", "reprojection", "rejection", "clip", "weight"};
        const auto match = std::find(std::begin(names), std::end(names), value);
        if (match == std::end(names)) Logger::Warn("Unknown TAA debug view: " + value);
        else {
            frameOptions.nativeTaa = true;
            frameOptions.temporalDebug = static_cast<TemporalDebugView>(match - std::begin(names));
        }
    }
    else if (name == "--msaa") {
        if (value == "1" || value == "2" || value == "4") {
            frameOptions.sceneSamples = static_cast<std::uint32_t>(value.front() - '0');
        } else {
            Logger::Warn("Expected --msaa=1, --msaa=2 or --msaa=4. argument=" + argument);
        }
    }
    else if (name == "--gpu-budget-ms") {
        if (const auto budget = positiveArgument(value)) frameOptions.dynamicResolution.targetGpuMs = *budget;
        else Logger::Warn("Expected a positive GPU budget in " + argument);
    }
    else if (name == "--render-scale" || name == "--min-render-scale") {
        const auto scale = positiveArgument(value);
        if (!scale || *scale > 1.f) Logger::Warn("Expected " + name + " in (0, 1]. argument=" + argument);
        else if (name == "--render-scale") frameOptions.renderScale = *scale;
        else frameOptions.dynamicResolution.minimumScale = *scale;
    }
    else if (name == "--exposure") {
        if (const auto exposure = positiveArgument(value)) frameOptions.display.exposure = *exposure;
        else Logger::Warn("Expected a positive exposure in " + argument);
    }
}

// 按命令行顺序叠加场景和画质选项。显式指定的重建模式在所有场景默认值之后统一应用。
static void applyRenderArgument(const std::string& argument, RenderFrameOptions& frameOptions,
    std::optional<UpscalerMode>& explicitUpscaler) {
    if (argument == "--fxaa" || argument == "--fxaa-low") {
        frameOptions.display.antiAliasing = DisplayAntiAliasing::FXAA;
        frameOptions.display.fxaaQuality = argument == "--fxaa-low" ? FxaaQuality::Low : FxaaQuality::High;
    }
    else if (argument == "--smaa") frameOptions.display.antiAliasing = DisplayAntiAliasing::SMAA;
    else if (argument == "--jitter-sequence") frameOptions.useHaltonJitter = true;
    else if (argument == "--taa") explicitUpscaler = UpscalerMode::NativeTaa;
    else if (argument == "--taau") explicitUpscaler = UpscalerMode::Taau;
    else if (argument == "--clustered-lights") frameOptions.localLighting.mode = LocalLightingMode::Clustered;
    else if (argument == "--ssao" || argument == "--gtao") {
        frameOptions.screenSpaceAo.enabled = true;
        frameOptions.screenSpaceAo.algorithm = argument == "--gtao" ? ScreenSpaceAoAlgorithm::Gtao : ScreenSpaceAoAlgorithm::Ssao;
    }
    else if (argument == "--hi-z") frameOptions.exportDepthHierarchy = true;
    else if (argument == "--ssr") frameOptions.screenSpaceReflection.enabled = true;
    else if (argument == "--ssr-trace") frameOptions.screenSpaceReflection.exportTrace = true;
    else if (argument == "--ssr-metrics") frameOptions.screenSpaceReflection.measureTrace = true;
    else if (argument == "--auto-exposure") frameOptions.display.autoExposure.enabled = true;
    else if (argument == "--filmic") frameOptions.display.toneCurve = ToneCurve::Filmic;
    else if (argument == "--depth-of-field") {
        frameOptions.depthOfField.enabled = true;
        frameOptions.depthOfField.focusMeters = 2.4f;
        frameOptions.depthOfField.fNumber = 1.2f;
    }
    else if (argument == "--lens-effects") {
        auto& lens = frameOptions.display.lens;
        lens.enabled = true;
        lens.vignette = .32f;
        lens.distortion = .035f;
        lens.chromaticAberration = .006f;
        lens.zoom = 1.08f;
        lens.grain = .035f;
    }
    else if (argument == "--display-dither") frameOptions.display.dither = true;
    else if (argument == "--scene-grade") {
        auto& grade = frameOptions.display.grade;
        grade.enabled = true;
        grade.whiteBalance = {1.08f, 1.f, .92f};
        grade.contrast = 1.10f;
        grade.highlights = {.08f, .02f, -.04f};
    }
    else if (argument == "--fog" || argument == "--height-fog") {
        frameOptions.analyticFog.enabled = true;
        frameOptions.analyticFog.heightFalloff = argument == "--height-fog" ? .35f : 0.f;
    }
    else if (argument == "--froxel-fog" || argument == "--froxel-height-fog") {
        frameOptions.froxelFog.enabled = true;
        frameOptions.analyticFog.heightFalloff = argument == "--froxel-height-fog" ? .35f : 0.f;
    }
    else if (argument == "--froxel-fog-timing") {
        frameOptions.froxelFog.enabled = true;
        frameOptions.froxelFog.measureGpu = true;
    }
    else if (argument == "--froxel-fog-history") {
        frameOptions.froxelFog.enabled = true;
        frameOptions.froxelFog.temporal.enabled = true;
    }
    else if (argument == "--bloom") frameOptions.bloom.enabled = true;
    else if (argument == "--dynamic-resolution") frameOptions.dynamicResolution.enabled = true;
    else applyRenderValue(argument, frameOptions, explicitUpscaler);
}

int WinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE hPrevInstance, _In_ LPSTR, _In_ int nShowCmd)
{
    std::string rootPath = findProjectRoot();
    Logger::Initialize(rootPath + "/logs", true);
    Logger::Info("RenderEngine starting. Project root: " + rootPath);

    glfwSetErrorCallback(glfw_error_callback);
    if (!glfwInit()) {
        Logger::Error("glfwInit failed.");
        Logger::Shutdown();
        return 1;
    }

    bool validation = false;
    bool smoke = false;
    bool clockSmoke = false;
    bool noUi = false;
    bool windowRecovery = false;
    auto vulkanUiSmoke = ViewerWorkbenchSmoke::None;
    ViewerImportOptions imports;
    ViewerSceneKind sceneKind = ViewerSceneKind::Default;
    bool sceneSpecified = false;
    bool invalidReplayRequest = false;
    ViewerShadowOptions shadowOptions;
    RenderFrameOptions frameOptions;
    ViewerPresentationSettings windowOptions;
    ViewerWindowReplay replay;
    std::filesystem::path projectPath;
    std::optional<UpscalerMode> explicitUpscaler;
    frameOptions.display.enabled = true;
    frameOptions.bloom.enabled = false;
    std::string backend = "opengl";
    int argumentCount = 0;
    const std::unique_ptr<wchar_t*, decltype(&LocalFree)> arguments(
        CommandLineToArgvW(GetCommandLineW(), &argumentCount), LocalFree);
    for (int i = 1; i < argumentCount; ++i) {
        const auto argument = std::filesystem::path(arguments.get()[i]).u8string();
        if (argument.compare(0, 10, "--backend=") == 0) backend = argument.substr(10);
        else if (argument.compare(0, 8, "--scene=") == 0) {
            const auto id = std::string_view(argument).substr(8);
            if (const auto* entry = findViewerScene(id)) {
                sceneKind = entry->kind;
                sceneSpecified = true;
                applyViewerSceneOptions(sceneKind, frameOptions);
            } else {
                invalidReplayRequest = true;
                Logger::Error("Unknown Viewer scene. id=" + std::string(id));
            }
        }
        else if (argument.compare(0, 7, "--tick=") == 0) {
            unsigned tick = 0;
            const auto* end = argument.data() + argument.size();
            const auto parsed = std::from_chars(argument.data() + 7, end, tick);
            if (parsed.ec == std::errc{} && parsed.ptr == end) replay.tick = tick;
            else {
                invalidReplayRequest = true;
                Logger::Error("Expected --tick with a non-negative integer.");
            }
        }
        else if (argument.compare(0, 17, "--scene-snapshot=") == 0) {
            replay.snapshot = std::filesystem::u8path(argument.substr(17));
            if (replay.snapshot.extension() != ".ppm") {
                invalidReplayRequest = true;
                Logger::Error("Expected --scene-snapshot with a .ppm file path.");
            }
        }
        else if (argument.compare(0, 10, "--project=") == 0) {
            projectPath = std::filesystem::u8path(argument.substr(10));
            if (projectPath.extension() != ".renderproj") {
                invalidReplayRequest = true;
                Logger::Error("Expected --project with a .renderproj file path.");
            }
        }
        else if (argument.compare(0, 20, "--project-ui-replay=") == 0) {
            replay.projectTrace = std::filesystem::u8path(argument.substr(20));
            if (replay.projectTrace.empty()) invalidReplayRequest = true;
        }
        else if (argument.compare(0, 21, "--lighting-ui-replay=") == 0) {
            replay.lightingTrace = std::filesystem::u8path(argument.substr(21));
            if (replay.lightingTrace.empty()) invalidReplayRequest = true;
        }
        else if (argument == "--workspace-dpi-replay") replay.dpiReplay = true;
        else if (argument == "--play-model") imports.play = true;
        else if (argument == "--model-smoke") imports.smoke = true;
        else if (argument == "--model-close-smoke") imports.smoke = imports.closeDuringUpload = true;
        else if (argument == "--model-close-workbench-smoke") {
            imports.smoke = imports.closeDuringUpload = imports.keepWorkbenchInSmoke = true;
        }
        else if (argument == "--session-clock-smoke") clockSmoke = true;
        else if (argument == "--window-recovery-smoke") windowRecovery = true;
        else if (argument.compare(0, 16, "--workspace-dir=") == 0) {
            replay.workspaceDirectory = std::filesystem::u8path(argument.substr(16));
            if (replay.workspaceDirectory.empty()) invalidReplayRequest = true;
        }
        else if (argument == "--no-ui") noUi = true;
        else if (argument == "--vulkan-ui-smoke") vulkanUiSmoke = ViewerWorkbenchSmoke::Controls;
        else if (argument == "--vulkan-ui-color-smoke") vulkanUiSmoke = ViewerWorkbenchSmoke::WindowColor;
        else if (argument == "--vulkan-ui-srgb-smoke") vulkanUiSmoke = ViewerWorkbenchSmoke::SrgbWindowColor;
        else if (argument == "--vsync=on" || argument == "--vsync=off") windowOptions.vsync = argument == "--vsync=on";
        else if (argument.compare(0, 8, "--vsync=") == 0) Logger::Warn("Expected --vsync=on or --vsync=off.");
        else if (argument.compare(0, 12, "--fps-limit=") == 0) {
            std::istringstream value(argument.substr(12));
            int limit = 0;
            if ((value >> limit) && value.eof() && limit >= 0 && limit <= ViewerPresentationSettings::maximumFrameLimit)
                windowOptions.frameLimit = limit;
            else Logger::Warn("Expected a frame limit from 0 to 1000.");
        }
        else if (argument.compare(0, 8, "--model=") == 0) imports.path = argument.substr(8);
        else if (argument == "--vk-validation") validation = true;
        else if (argument == "--vulkan-smoke") smoke = true;
        else if (argument == "--taa-demo" || argument == "--local-fog-demo") {
            sceneKind = argument == "--taa-demo" ? ViewerSceneKind::Temporal : ViewerSceneKind::LocalFog;
            applyViewerSceneOptions(sceneKind, frameOptions);
        }
        else if (argument == "--shadow-demo") sceneKind = ViewerSceneKind::Shadow;
        else if (argument == "--spot-shadow-demo") sceneKind = ViewerSceneKind::SpotShadow;
        else if (argument == "--directional-fog-demo" || argument == "--local-light-fog-demo") {
            const bool local = argument == "--local-light-fog-demo";
            sceneKind = local ? ViewerSceneKind::SpotShadow : ViewerSceneKind::Shadow;
            frameOptions.froxelFog.enabled = true;
            if (local) frameOptions.froxelFog.localLighting.enabled = true;
            else frameOptions.froxelFog.directionalLighting.enabled = true;
            frameOptions.analyticFog.color = glm::vec3(0.f);
            frameOptions.analyticFog.extinction = local ? .45f : .3f;
            frameOptions.analyticFog.maxDistance = 12.f;
        }
        else if (argument == "--point-shadow-demo") sceneKind = ViewerSceneKind::PointShadow;
        else if (argument == "--pbr-grid-demo") sceneKind = ViewerSceneKind::PbrGrid;
        else if (argument == "--glass-demo") sceneKind = ViewerSceneKind::Glass;
        else if (argument == "--weighted-transparency-demo") sceneKind = ViewerSceneKind::WeightedTransparency;
        else if (argument == "--shadow-cascades=3") shadowOptions.cascadeCount = 3;
        else if (argument == "--shadow-cascades=4") shadowOptions.cascadeCount = 4;
        else if (argument == "--shadow-cascade-debug") shadowOptions.visualizeCascades = true;
        else if (argument == "--shadow-filter=hard") shadowOptions.filter = DirectionalShadowFilter::Hard;
        else if (argument == "--shadow-filter=3x3") shadowOptions.filter = DirectionalShadowFilter::PCF3x3;
        else if (argument == "--shadow-filter=5x5") shadowOptions.filter = DirectionalShadowFilter::PCF5x5;
        else applyRenderArgument(argument, frameOptions, explicitUpscaler);
    }
    if (explicitUpscaler) {
        frameOptions.upscaler = *explicitUpscaler;
        frameOptions.nativeTaa = false;
    }
    int result = 1;
    const bool smokeMode = smoke || imports.smoke || clockSmoke || windowRecovery || vulkanUiSmoke != ViewerWorkbenchSmoke::None;
    if (!sceneSpecified && sceneKind == ViewerSceneKind::Default && !smokeMode && imports.path.empty() && projectPath.empty())
        sceneKind = ViewerSceneKind::PbrGrid;
    const bool lightingTrace = !replay.lightingTrace.empty();
    if (lightingTrace && (backend != "opengl" || noUi || smokeMode || sceneKind != ViewerSceneKind::PbrGrid ||
        !projectPath.empty() || !replay.workspaceDirectory.empty() || replay.tick || !replay.snapshot.empty()))
        invalidReplayRequest = true;
    if (!arguments || invalidReplayRequest || (replay.dpiReplay && replay.projectTrace.empty()) ||
        ((replay.tick || !replay.snapshot.empty()) && smokeMode) ||
        (!replay.snapshot.empty() && !imports.path.empty()) ||
        (!projectPath.empty() && (smokeMode || !imports.path.empty())) ||
        (!replay.projectTrace.empty() && (noUi || projectPath.empty() || replay.tick || !replay.snapshot.empty()))) {
        Logger::Error("Viewer replay requires a registered scene outside the other smoke modes.");
    } else if (clockSmoke && (smoke || imports.smoke || !imports.path.empty())) {
        Logger::Error("The Viewer clock smoke requires its own model fixture.");
    } else if (vulkanUiSmoke != ViewerWorkbenchSmoke::None && (backend != "vulkan" || smoke || clockSmoke || imports.smoke || noUi ||
        !imports.path.empty() || sceneKind != ViewerSceneKind::Default)) {
        Logger::Error("The Vulkan UI smoke requires the default Vulkan workbench scene.");
    } else if (windowRecovery && (noUi || !windowOptions.vsync || imports.smoke || smoke || clockSmoke ||
        vulkanUiSmoke != ViewerWorkbenchSmoke::None || sceneKind != ViewerSceneKind::Default || !imports.path.empty())) {
        Logger::Error("The window recovery smoke requires the default workbench with VSync on.");
    } else {
        if (clockSmoke) {
            imports.path = "tests/fixtures/two_joints_morph.gltf";
            imports.play = true;
        }
        if (backend == "opengl") {
            result = runOpenGLViewer(rootPath, frameOptions, sceneKind, shadowOptions, imports, clockSmoke, noUi,
                windowRecovery, windowOptions, replay, projectPath);
        }
        else if (backend == "vulkan") {
#ifdef RENDER_ENGINE_VULKAN
            result = runVulkanViewer(rootPath, validation || smoke || windowRecovery ||
                vulkanUiSmoke != ViewerWorkbenchSmoke::None, smoke, frameOptions, sceneKind, shadowOptions, imports,
                clockSmoke, noUi, vulkanUiSmoke, windowRecovery, windowOptions, replay, projectPath);
#else
            Logger::Error("Vulkan backend requires configuring with BUILD_VULKAN=ON.");
#endif
        }
        else {
            Logger::Error("Unknown rendering backend. backend=" + backend);
        }
    }
    glfwTerminate();
    Logger::Info("RenderEngine shutdown.");
    Logger::Shutdown();
    return result;
}

static std::vector<std::uint8_t> readOpenGLWindowRgb(int width, int height, int x = 0, int yOrigin = 0) {
    const auto rowBytes = std::size_t(width) * 3;
    std::vector<std::uint8_t> pixels(rowBytes * height);
    GLint packAlignment = 0;
    glGetIntegerv(GL_PACK_ALIGNMENT, &packAlignment);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(x, yOrigin, width, height, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
    glPixelStorei(GL_PACK_ALIGNMENT, packAlignment);
    // OpenGL 从窗口左下角读回，验收图像按左上角开始存储。
    for (int y = 0; y < height / 2; ++y) {
        const auto first = pixels.begin() + y * rowBytes;
        std::swap_ranges(first, first + rowBytes, pixels.begin() + (height - 1 - y) * rowBytes);
    }
    return pixels;
}

static int requestOpenGLSwapInterval(bool vsync) {
    const int interval = vsync ? 1 : 0;
    glfwSwapInterval(interval);
#if defined(_WIN32) && !defined(IMGUI_IMPL_OPENGL_ES2)
    // 随项目提供的 GLFW 3.2 在桌面合成下可能自行等待，同时把 WGL 间隔设成零。
    // 只在当前窗口确实出现该组合时改用驱动同步，保留其他平台和驱动的原有请求。
    if (glfwExtensionSupported("WGL_EXT_swap_control")) {
        using GetInterval = int (WINAPI*)();
        using SetInterval = BOOL (WINAPI*)(int);
        const auto get = reinterpret_cast<GetInterval>(glfwGetProcAddress("wglGetSwapIntervalEXT"));
        const auto set = reinterpret_cast<SetInterval>(glfwGetProcAddress("wglSwapIntervalEXT"));
        if (get && set && vsync && get() == 0) {
            // 先取消窗口库的等待，再启用驱动间隔。无法验证时恢复窗口库的同步策略。
            glfwSwapInterval(0);
            if (!set(interval) || get() != interval) {
                glfwSwapInterval(interval);
                Logger::Warn("WGL swap interval unavailable. Restored GLFW synchronization.");
            }
        }
        if (get) Logger::Info("OpenGL swap interval requested=" + std::to_string(interval) +
            ", WGL reported=" + std::to_string(get()));
    }
#endif
    return interval;
}

static RenderedFrame renderOpenGLScene(ViewerProject& project, const RenderFrameOptions& options,
    OpenGLRenderContext& context, OpenGLGraphViewer& viewer, std::optional<GraphProfiler>& profiler,
    const ViewerFrameCosts& costs, double start) {
    // 控件在呈现后更新。采样、复制和计时必须使用本帧开始时的同一个决定。
    const bool sample = viewer.needsSample(start);
    const bool recordTiming = costs.detailed || sample;
    if (viewer.panel.visible || costs.detailed) {
        if (!profiler) profiler.emplace(context);
        if (recordTiming) profiler->prepare(costs.frame, options.viewId);
        else profiler->poll(); // 两次采样之间以及冻结时仍需回收此前的时间戳。
        if (viewer.panel.visible) viewer.panel.match(profiler->latest());
        if (costs.detailed) context.beginDrawStatistics();
    } else profiler.reset();

    const auto overrides = viewer.inspectionOptions(options, sample);
    if (sample) viewer.begin(*profiler, context, start);
    auto frame = project.renderer.renderFrame(project.session.scene(), project.session.camera(),
        overrides ? *overrides : options, recordTiming ? &*profiler : nullptr);
    if (sample) viewer.finish(*profiler, context, frame);
    return frame;
}

static void logOpenGLReflectionMetrics(Renderer& renderer, const RenderedFrame& frame) {
    const auto counts = renderer.readLastScreenSpaceReflectionMetrics();
    if (!counts) Logger::Info("OpenGL Viewer SSR measurement unavailable for this frame.");
    else if (const auto eligible = counts->eligiblePixels()) {
        Logger::Info("OpenGL Viewer SSR hit rate=" + std::to_string(100.0 * counts->hitPixels / eligible) + "% (" +
            std::to_string(counts->hitPixels) + "/" + std::to_string(eligible) + ")" +
            (frame.screenSpaceReflectionApplied ? ", probe fallback=" : ", trace misses=") +
            std::to_string(counts->missedPixels) + ".");
    } else Logger::Info("OpenGL Viewer SSR sample has no eligible opaque pixels.");
}

static int runOpenGLViewer(const std::string& rootPath, RenderFrameOptions& frameOptions, ViewerSceneKind sceneKind,
    const ViewerShadowOptions& shadowOptions, const ViewerImportOptions& imports, bool clockSmoke, bool noUi,
    bool windowRecovery, ViewerPresentationSettings windowOptions, const ViewerWindowReplay& replay,
    const std::filesystem::path& projectPath) try {
    // 选择当前平台的 OpenGL 上下文和 GLSL 版本。
#if defined(IMGUI_IMPL_OPENGL_ES2)
    // OpenGL ES 2.0 对应 GLSL 100
    const char* glsl_version = "#version 100";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
    glfwWindowHint(GLFW_CLIENT_API, GLFW_OPENGL_ES_API);
#elif defined(__APPLE__)
    // OpenGL 3.2 对应 GLSL 150
    const char* glsl_version = "#version 150";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);  // 仅适用于 OpenGL 3.2 及以上版本
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);            // macOS 要求启用前向兼容
#else
    // 优先使用具有核心 Compute 的上下文，图形着色器继续使用 GLSL 330。
    const char* glsl_version = "#version 330";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
#endif

    // 创建窗口和图形上下文
    std::unique_ptr<GLFWwindow, decltype(&glfwDestroyWindow)> windowOwner(
        glfwCreateWindow(SRC_WIDTH, SRC_HEIGHT, "Render Engine", nullptr, nullptr), glfwDestroyWindow);
#if !defined(IMGUI_IMPL_OPENGL_ES2) && !defined(__APPLE__)
    if (!windowOwner) {
        Logger::Warn("OpenGL 4.3 context unavailable. Retrying OpenGL 4.2 for the graphics path.");
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
        windowOwner.reset(glfwCreateWindow(SRC_WIDTH, SRC_HEIGHT, "Render Engine", nullptr, nullptr));
    }
#endif
    GLFWwindow* window = windowOwner.get();
    if (!window) {
        Logger::Error("Failed to create GLFW window.");
        return 1;
    }
    glfwMakeContextCurrent(window);
    glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
    auto requestedSwapInterval = requestOpenGLSwapInterval(windowOptions.vsync);
    Logger::Info("OpenGL window requested VSync=" + std::to_string(requestedSwapInterval) +
        ", frame limit=" + std::to_string(windowOptions.frameLimit));

    if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress))
    {
        Logger::Error("Failed to initialize GLAD");
        return -1;
    }

    if (glDebugMessageCallback) {
        glEnable(GL_DEBUG_OUTPUT);
        glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
        glDebugMessageCallback(opengl_debug_message_callback, nullptr);
        Logger::Info("OpenGL debug callback enabled.");
    }
    else {
        Logger::Warn("OpenGL debug callback is not available on this driver/context.");
    }

    OpenGLRenderContext openGLRenderContext;
    if (const auto device = openGLRenderContext.deviceInfo()) {
        Logger::Info("OpenGL context ready. version=" + std::to_string(device->apiMajor) + "." + std::to_string(device->apiMinor) +
            ", compute=" + (openGLRenderContext.computeCapabilities() ? "available" : "unavailable") +
            ", renderer=" + device->deviceName);
    }
    // 主屏模式只提供诊断参考。窗口可能在其他屏幕上，实际呈现节奏还取决于合成器和驱动。
    if (auto* primary = glfwGetPrimaryMonitor()) {
        if (const auto* mode = glfwGetVideoMode(primary); mode && mode->refreshRate > 0) {
            Logger::Info("Primary display mode: " + std::to_string(mode->width) + "x" + std::to_string(mode->height) +
                " @ " + std::to_string(mode->refreshRate) + " Hz");
        }
    }
    auto screenQuad = createFullscreenQuad(openGLRenderContext);
    openGLRenderContext.windowsWidth = SRC_WIDTH;
    openGLRenderContext.windowsHeight = SRC_HEIGHT;
    ViewerProjects projects(openGLRenderContext, rootPath, ViewerLegacyScene::OpenGL, shadowOptions, sceneKind, imports, projectPath);
    std::shared_ptr<Shader> screenShader;
    ViewerWindowInput windowInput(window);
    OpenGLWorkbenchUi workbenchUi;
    Workspace workspace;
    EditorUI editorUI;
    if (replay.dpiReplay) editorUI.setFacePicking(true);
    ViewerClockSmoke clockTest(clockSmoke);
    std::optional<ProjectAction> projectAction;
    std::string shownDemoLabel;
    std::optional<SsaaOptions> galleryPreference;
    const auto prepareProject = [&](const ViewerProject* replaced) {
        auto& session = projects.current().session;
        prepareViewerProjectFrame(session, sceneKind, frameOptions, replay.tick, replaced);
        session.document().effects().bind(frameOptions);
        // 只在没有其他抗锯齿或缩放请求时给展厅选用超采样。离开时恢复原偏好。
        if (session.sceneEntry().kind == ViewerSceneKind::Orrery || session.sceneEntry().kind == ViewerSceneKind::Showroom) {
            if (!galleryPreference) {
                galleryPreference = frameOptions.ssaa;
                if (frameOptions.ssaa.scale == SsaaScale::Off && frameOptions.renderScale == 1.f &&
                    !frameOptions.dynamicResolution.enabled && !frameOptions.requestsTemporalReconstruction() &&
                    frameOptions.sceneSamples == 1 && frameOptions.display.antiAliasing == DisplayAntiAliasing::None)
                    frameOptions.ssaa.scale = SsaaScale::Double;
            }
        } else if (galleryPreference) {
            frameOptions.ssaa = *galleryPreference;
            galleryPreference.reset();
        }
        windowInput.bind(session);
        editorUI.selectNode(session.scene(), session.initialSelection(), session.sceneEntry().kind == ViewerSceneKind::PbrGrid);
        shownDemoLabel = session.sceneLabel();
        const auto title = shownDemoLabel.empty() ? "Render Engine | OpenGL" : "Render Engine | OpenGL | " + shownDemoLabel;
        glfwSetWindowTitle(window, title.c_str());
    };
    prepareProject(nullptr);
    if (!noUi && !workbenchUi.initialize(window, glsl_version)) {
        Logger::Error("Failed to initialize the OpenGL workbench UI.");
        return 1;
    }
    ViewerStyle style;
    if (!noUi) glfwSetWindowSize(window, 1280, 720);
    const bool snapshot = !replay.snapshot.empty();
    if (snapshot && !noUi) ImGui::GetIO().IniFilename = nullptr;
    bool snapshotWritten = false;
    std::optional<ViewerWindowRecovery> recovery;
    if (windowRecovery) recovery.emplace(window, std::filesystem::u8path(rootPath) / "logs/viewer-recovery/gl", false);
    ViewerProfiler profiler;
    OpenGLGraphViewer graphViewer;
    bool previewShader = false;
    ViewerMemory memory;
    bool sampleMemory = false;
    std::optional<GraphProfiler> graphProfiler;
    bool sampleProfiler = false;
    std::uint64_t hostFrame = 0;
    double limitMs = 0.;
    RenderViewId lastView = frameOptions.viewId;
    const auto resetProfiler = [&] {
        profiler.reset();
        if (graphProfiler) graphProfiler->reset();
        limitMs = 0.;
    };
    bool recoveryPassed = false;
    std::optional<ViewerProjectReplay> projectReplay;
    if (!replay.projectTrace.empty()) projectReplay.emplace(window, replay.projectTrace / "gl", replay.dpiReplay);
    std::optional<ViewerLightingReplay> lightingReplay;
    if (!replay.lightingTrace.empty()) {
        lightingReplay.emplace(window, replay.lightingTrace, rootPath);
        Logger::Info(std::string("Lighting replay GPU: ") + reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
    }
    if (recovery) workspace.activate(WorkspacePanel::Rendering);
    const auto workspaceFile = !noUi
        ? openViewerWorkspace(workspace, replay, clockSmoke || imports.smoke || windowRecovery || lightingReplay.has_value())
        : std::filesystem::path{};
    bool projectReplayPassed = false;

    const glm::vec3 outputLevels = openGLColorQuantizationLevels(GL_BACK_LEFT);
    std::uint32_t presentationFrame = 0;

    unsigned replayInputFrame = 0;
    // 主循环
#ifdef __EMSCRIPTEN__
    EMSCRIPTEN_MAINLOOP_BEGIN
#else
    while (true)
#endif
    {
        const auto frameStart = glfwGetTime();
        glfwPollEvents();
        if (noUi && windowInput.closeShortcut(workspace)) glfwSetWindowShouldClose(window, GLFW_TRUE);
        if (glfwWindowShouldClose(window) && !projectAction) {
            if (noUi) break;
            glfwSetWindowShouldClose(window, GLFW_FALSE);
            if (glfwGetWindowAttrib(window, GLFW_ICONIFIED) == GLFW_TRUE) glfwRestoreWindow(window);
            projectAction = ProjectAction{ProjectActionKind::Close, projects.current().session.scene().getInstanceId(), {}};
        }
        if (projectAction) {
            auto update = projects.apply(*projectAction);
            projectAction.reset();
            if (update.closeWindow) break;
            if (update.previous) {
                resetProfiler();
                memory = {};
                graphViewer.close();
                prepareProject(update.previous.get());
                lastView = frameOptions.viewId;
                screenShader.reset();
                update.previous->session.close();
            }
        }
        auto& project = projects.current();
        auto& assetManager = project.assets;
        auto& renderer = project.renderer;
        auto& session = project.session;
        auto& scene = session.scene();
        auto& loader = session.modelImport();
        int display_w = 0, display_h = 0;
        glfwGetFramebufferSize(window, &display_w, &display_h);
        if (glfwGetWindowAttrib(window, GLFW_ICONIFIED) || display_w <= 0 || display_h <= 0) {
            windowInput.suspend();
            resetProfiler();
            session.suspendFrame();
            if (recovery) recovery->observeMinimizedWindow();
            glfwWaitEventsTimeout(0.01);
            continue;
        }
        if (!(lastView == frameOptions.viewId)) {
            resetProfiler();
            lastView = frameOptions.viewId;
            graphViewer.close();
        }
        ViewerFrameCosts costs;
        costs.frame = ++hostFrame;
        costs.limit = limitMs;
        if (projectReplay) projectReplay->beforeImports(session);
        session.pollImports(frameOptions);
        if (requestedSwapInterval != static_cast<int>(windowOptions.vsync))
            requestedSwapInterval = requestOpenGLSwapInterval(windowOptions.vsync);
        const float uiScale = projectReplay ? projectReplay->uiScale() :
            (recovery || noUi || lightingReplay ? 1.f : viewerWindowScale(window));
        const double editorStart = glfwGetTime();
        if (!noUi) {
            windowInput.beforeUiFrame();
            workbenchUi.beginFrame(style.prepare(uiScale));
        }
        auto windowStatus = viewerWindowStatus(window, "OpenGL",
            requestedSwapInterval ? "Requested interval 1" : "Requested interval 0", display_w, display_h);
        windowStatus.presentationFps = profiler.live().fps();
        windowStatus.uiScale = uiScale;
        auto layout = workspace.layout(windowStatus, !noUi);
        const auto* previous = windowInput.previous(layout, session, frameOptions.viewId);
        WorkbenchActions actions;
        if (!noUi) {
            actions = windowInput.route(previous, editorUI.dragging(session.document()));
            if (lightingReplay || projectReplay) {
                const auto& keys = actions.input;
                Logger::Info("Replay input frame=" + std::to_string(replayInputFrame++) +
                    " focused=" + std::to_string(keys.focused) + " popup=" + std::to_string(keys.popup) +
                    " panel=" + std::to_string(keys.panelMouse) + " active=" + std::to_string(keys.panelActive) +
                    " left=" + std::to_string(keys.leftDown) + " key=" + std::to_string(int(keys.key)) +
                    " pointer=" + std::to_string(keys.pointer.x) + "," + std::to_string(keys.pointer.y) +
                    " presented=" + std::to_string(previous != nullptr) + " cancel=" + std::to_string(actions.cancel));
            }
            if (editorUI.workspaceActions(workspace, windowStatus, actions, graphViewer.panel.frozen)) glfwSetWindowShouldClose(window, GLFW_TRUE);
            // 最大化或退出临时层会改变可见区域。新布局必须与上一呈现重新比对。
            layout = workspace.layout(windowStatus);
            previous = windowInput.previous(layout, session, frameOptions.viewId);
            editorUI.interact(scene, session.document(), previous, actions);
        }
        const double editorEnd = glfwGetTime();
        const auto input = windowInput.sample(session.isTemporalDemo(), previous, noUi ? nullptr : &actions);
        const auto& area = layout.pixels;
        const double resizeStart = glfwGetTime();
        renderer.resize(area.size.x, area.size.y);
        glViewport(0, 0, display_w, display_h);
        const auto& clearColor = frameOptions.clearColor;
        glClearColor(clearColor.x * clearColor.w, clearColor.y * clearColor.w, clearColor.z * clearColor.w, clearColor.w);
        glClear(GL_COLOR_BUFFER_BIT);
        const double resizeEnd = glfwGetTime();
        if (!replay.tick) {
            double time;
            if (lightingReplay) time = lightingReplay->frameTime();
            else if (recovery) time = recovery->frameTime();
            else if (projectReplay) time = projectReplay->frameTime();
            else time = clockTest.frameTime(glfwGetTime(), session);
            session.advanceFrame(time, input, frameOptions);
        }
        if (session.isTemporalDemo()) {
            const auto label = session.sceneLabel();
            if (shownDemoLabel != label) {
                shownDemoLabel = label;
                glfwSetWindowTitle(window, ("Render Engine | OpenGL | " + label).c_str());
            }
        }
        const auto meshRevision = scene.meshEditRevision();
        const double renderStart = glfwGetTime();
        costs.detailed = sampleProfiler;
        auto& graphPanel = graphViewer.panel;
        const bool inspecting = graphPanel.visible;
        const auto frame = renderOpenGLScene(project, frameOptions, openGLRenderContext, graphViewer,
            graphProfiler, costs, renderStart);
        // 工作台由 EditorUI 消费测量。无 UI 时在下一次提交覆盖结果前只读回一次。
        if (noUi && frameOptions.screenSpaceReflection.measureTrace) {
            logOpenGLReflectionMetrics(renderer, frame);
            frameOptions.screenSpaceReflection.measureTrace = false;
        }
        const double renderEnd = glfwGetTime();
        costs.update = 1000. * (editorStart - frameStart + resizeStart - editorEnd + renderStart - resizeEnd);
        costs.render = 1000. * (resizeEnd - resizeStart + renderEnd - renderStart);
        costs.extraction = frame.extractionMs;
        costs.scene = frame.sceneExtent;
        costs.display = frame.displayExtent;
        costs.samples = frame.sceneSamples;
        costs.upscaler = frame.appliedUpscaler;
        if (costs.detailed) {
            costs.instancingRequested = frameOptions.enableInstancing;
            costs.lodCandidates = frame.lodCandidates;
            costs.simplifiedItems = frame.simplifiedItems;
            const auto& stats = renderer.getRenderStats();
            for (const auto& pass : {stats.opaqueInstancing, stats.shadowInstancing, stats.surfaceInstancing}) {
                costs.instancedDraws += pass.draws;
                costs.batchedItems += pass.instances;
            }
        }
        frameOptions.resetMotionHistory = false;
        // 只有 OpenGL 窗口视口在这里从左上原点换到左下原点。
        glViewport(area.origin.x, display_h - area.origin.y - area.size.y, area.size.x, area.size.y);

        glDisable(GL_DEPTH_TEST); // 绘制屏幕四边形时关闭深度测试，确保画面能够呈现。
        glDepthMask(GL_FALSE);
        glDisable(GL_CULL_FACE);
        if (!screenShader || previewShader != inspecting) {
            ShaderHandle handle(ShaderLibrary::ScreenShaderName());
            if (inspecting) handle.defines.emplace_back("ENGINE_GRAPH_PREVIEW");
            screenShader = assetManager.getShaderLibrary().getPassStrict(handle, ShaderPassType::Forward);
            previewShader = inspecting;
        }
        const bool showsFogSlice = frame.froxelDebugColor != nullptr;
        const auto* presentedColor = inspecting ? graphViewer.preview() : showsFogSlice ? frame.froxelDebugColor : frame.displayColor;
        const bool displayedFrame = presentedColor && screenShader && screenQuad && (inspecting || frame.displayExtent == area.size);
        if (inspecting && presentedColor && !displayedFrame) graphPanel.status = "诊断呈现程序或屏幕几何不可用";
        const bool shaderDither = !inspecting && displayedFrame && frame.presentationDither && !showsFogSlice &&
            outputLevels != glm::vec3(0.f);
        if (displayedFrame) {
            const ScopedOpenGLShaderDither dither(shaderDither);
            screenShader->use();
            screenShader->setInt("screenTexture", 0);
            if (inspecting) screenShader->setInt("previewMode", graphImages[graphPanel.captured].mode);
            screenShader->setVec3("outputQuantizationLevels", shaderDither ? outputLevels : glm::vec3(0.f));
            screenShader->setInt("ditherSeed", static_cast<int>(presentationFrame++ & 0x7fffffffu));
            openGLRenderContext.bindTexture2D(0, presentedColor);
            openGLRenderContext.draw(*screenQuad, 0, 6);
        }
        glViewport(0, 0, display_w, display_h);
        if (costs.detailed) costs.draws = openGLRenderContext.endDrawStatistics();
        const double screenEnd = glfwGetTime();
        costs.screen = 1000. * (screenEnd - renderEnd);
        EditorPresentation presentation;
        presentation.layout = layout;
        if (displayedFrame) {
            presentation.content = EditorDisplayContent::Scene;
            if (inspecting) presentation.content = EditorDisplayContent::GraphPreview;
            else if (showsFogSlice) presentation.content = EditorDisplayContent::FroxelSlice;
            else if (frame.exposure == ExposureStatus::DisplayDiagnostic)
                presentation.content = EditorDisplayContent::TemporalDiagnostic;
            presentation.dither = shaderDither;
        }
        if (!noUi) {
            ModelImportAction action{loader.status(), loader.busy(), loader.retryable()};
            EditorWindowControls windowControls{windowOptions, windowStatus};
            windowControls.profiler = &profiler;
            // 仅在分析器的内存页可见时按墙钟采样。快照前后不要求 GPU 空闲。
            if (sampleMemory && screenEnd >= memory.nextSample) {
                memory.sample = {hostFrame, processMemory(), projectAssetMemory(assetManager, scene),
                    openGLRenderContext.memoryStats(), renderer.memoryStats(), frame.froxelFog.imageBytes};
                memory.nextSample = screenEnd + .5;
            }
            windowControls.memory = &memory;
            windowControls.graph = &graphPanel;
            auto controls = projects.interaction();
            const MaterialTextureAction textureAction{"Change Floor Texture", session.floorTarget()};
            editorUI.draw(renderer, scene, assetManager, frame, presentation,
                frameOptions, action, session.document(), session.textures(), textureAction, &windowControls, &controls, &workspace);
            if (graphPanel.exportRequested) {
                // 已绘制视口，尚未叠加工作台。只在显式导出时同步读取实际显示区域。
                auto rgb = inspecting && displayedFrame ? readOpenGLWindowRgb(area.size.x, area.size.y, area.origin.x,
                    display_h - area.origin.y - area.size.y) : std::vector<std::uint8_t>{};
                graphViewer.save(std::filesystem::u8path(Logger::GetLogFilePath()).parent_path(), area.size, rgb);
            }
            if (windowControls.inspectGraph) graphPanel.visible = true;
            else if (inspecting) graphViewer.close();
            sampleProfiler = windowControls.sampleProfiler;
            sampleMemory = windowControls.sampleMemory;
            if (!sampleMemory) memory.nextSample = 0.;
            if (windowControls.setMemoryBaseline) memory.baseline = memory.sample;
            if (windowControls.resetProfiler) resetProfiler();
            if (windowControls.resetCamera) windowInput.resetCamera(session, frameOptions);
            if (editorUI.applyFocus(scene, session.camera(), layout)) {
                // 临时面板在图像上方，窄屏时会挡住聚焦后的中心。常驻停靠布局保持原样。
                workspace.temporaryOpen = false;
                frameOptions.resetMotionHistory = true;
            }
            projectAction = std::move(controls.action);
            if (action.cancel) loader.cancel();
            else if (!action.selectedPath.empty()) loader.start(scene, std::move(action.selectedPath));
            else if (action.retry) loader.retry(scene);
            if (recovery) recovery->afterEditorDraw();
            if (projectReplay) projectReplay->afterEditorDraw(session, frame, windowStatus,
                frameOptions.renderScale, editorUI.selectedNodeId(), editorUI.selectedFace(), workspace);
            if (lightingReplay) lightingReplay->afterEditorDraw(session, frame, editorUI.selection(),
                projectAction, frameOptions.froxelFog, actions);
            workbenchUi.render();
        }

        costs.editor = 1000. * (editorEnd - editorStart + glfwGetTime() - screenEnd);
        const bool capture = recovery || snapshot || (lightingReplay && lightingReplay->wantsPixels()) ||
            (projectReplay && projectReplay->wantsPixels());
        auto windowPixels = capture ? readOpenGLWindowRgb(display_w, display_h) : std::vector<std::uint8_t>{};
        const double swapStart = glfwGetTime();
        glfwSwapBuffers(window);
        const double presentedAt = glfwGetTime();
        costs.swap = 1000. * (presentedAt - swapStart);
        profiler.presented(presentedAt, costs);
        if (costs.detailed) profiler.updateGpu(*graphProfiler);
        windowInput.presented({layout, scene.getInstanceId(), frameOptions.viewId, frame.view,
            presentation.content, frame.displayLensRemapsCoordinates, meshRevision});
        if (lightingReplay) {
            if (!displayedFrame) throw std::runtime_error("Lighting replay did not present its scene.");
            if (lightingReplay->afterPresent(windowStatus, windowPixels, glfwGetTime() - frameStart)) break;
        }
        if (projectReplay) {
            if (!displayedFrame) throw std::runtime_error("OpenGL project replay did not present its scene.");
            projectReplayPassed = projectReplay->afterPresent(windowStatus, capture ? &windowPixels : nullptr);
            if (projectReplayPassed) break;
        }
        if (snapshot) {
            if (!displayedFrame) throw std::runtime_error("OpenGL Viewer snapshot did not present its scene.");
            writeViewerWindowSnapshot(replay.snapshot, {display_w, display_h}, windowPixels);
            Logger::Info(std::string("OpenGL Viewer snapshot. scene=") + session.sceneEntry().id +
                ", seconds=" + std::to_string(frameOptions.time) + ", path=" + replay.snapshot.u8string());
            snapshotWritten = true;
            break;
        }
        if (recovery) {
            if (!displayedFrame) throw std::runtime_error("OpenGL recovery did not present its scene.");
            const auto expectedMode = recovery->frame() < 3 ? "Requested interval 1" : "Requested interval 0";
            if (recovery->afterPresent(windowStatus, frameOptions.time, windowOptions.vsync, expectedMode, &windowPixels)) {
                recoveryPassed = true;
                break;
            }
        }
        if (clockTest.presented(session, frameOptions.time, displayedFrame, frameStart)) break;
        if (loader.presented(renderer.getRenderStats(), displayedFrame)) break;
        const double limitStart = glfwGetTime();
        limitViewerFrameRate(frameStart, windowOptions.frameLimit);
        limitMs = windowOptions.frameLimit ? 1000. * (glfwGetTime() - limitStart) : 0.;
    }
#ifdef __EMSCRIPTEN__
    EMSCRIPTEN_MAINLOOP_END;
#endif
    auto& session = projects.current().session;
    session.close();
    saveViewerWorkspace(workspace, workspaceFile);
    workbenchUi.shutdown();
    return session.modelImport().succeeded() && clockTest.succeeded() && (!recovery || recoveryPassed) &&
        (!lightingReplay || lightingReplay->complete()) && (!snapshot || snapshotWritten) && (!projectReplay || projectReplayPassed) ? 0 : 1;
}
catch (const std::exception& error) {
    Logger::Error(error.what());
    return 1;
}
