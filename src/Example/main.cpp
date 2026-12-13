#include "ViewerModelImport.h"
#include "ViewerScene.h"
#include "FlyCameraController.h"
#include "OpenGLPresentation.h"

#include <glad.h>
#include <glfw3.h>
#include "ViewerTemporalInput.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include<Engine/Scene/Scene.h>
#include <Engine/Base/Camera.h>
#include<Engine/Base/Light.h>
#include <Engine/RHI/OpenGL/OpenGLRenderContext.h>
#include<Engine/Renderer/Renderer.h>
#include <Engine/Renderer/FullscreenQuad.h>
#include<Engine/Assets/AssetManager.h>
#include<Engine/Base/Logger.h>
#include <RHI/Shader.h>
#include <Editor/EditorUI.h>
#include <imgui.h>

#include <iostream>
#include <algorithm>
#include <iterator>
#include <cmath>
#include <memory>
#include <optional>

#include<Engine/Base/Constants.h>

#include "Windows.h"
#include <windows.h>
#include <sstream>

#if defined(_MSC_VER) && (_MSC_VER >= 1900) && !defined(IMGUI_DISABLE_WIN32_FUNCTIONS)
#pragma comment(lib, "legacy_stdio_definitions")
#endif

using namespace realtimerenderingengine;
using std::to_string;

#ifdef RENDER_ENGINE_VULKAN
int runVulkanViewer(const std::string& rootPath, bool validation, bool smoke, const RenderFrameOptions& initialOptions,
    ViewerSceneKind sceneKind, const ViewerShadowOptions& shadowOptions, const ViewerImportOptions& imports);
#endif

static void mouse_button_callback(GLFWwindow* window, int button, int action, int mods);
void scroll_callback(GLFWwindow* window, double xoffset, double yoffset);
static void processInput(GLFWwindow* window, bool inputAvailable);
static int runOpenGLViewer(const std::string& rootPath, RenderFrameOptions& frameOptions, ViewerSceneKind sceneKind,
    const ViewerShadowOptions& shadowOptions, const ViewerImportOptions& imports);

// 初始窗口尺寸
const unsigned int SRC_WIDTH = 800;
const unsigned int SRC_HEIGHT = 600;

// 相机
Camera camera(glm::vec3(0.0f, 0.0f, 3.0f));
static FlyCameraController flyCamera(camera);

// 帧计时
float deltaTime = 0.0f;	
float lastFrame = 0.0f;

// 光照
glm::vec3 lightPos(1.2f, 1.0f, 2.0f);



//int main(int argc, char* argv[])

bool debugGPU = true;

static bool directoryExists(const std::string& path)
{
    DWORD attributes = GetFileAttributesA(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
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

//int main(int, char**)
int WinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE hPrevInstance, _In_ LPSTR lpCmdLine, _In_ int nShowCmd)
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
    ViewerImportOptions imports;
    ViewerSceneKind sceneKind = ViewerSceneKind::Default;
    ViewerShadowOptions shadowOptions;
    RenderFrameOptions frameOptions;
    std::optional<UpscalerMode> explicitUpscaler;
    frameOptions.display.enabled = true;
    frameOptions.bloom.enabled = false;
    std::string backend = "opengl";
    std::istringstream arguments(lpCmdLine ? lpCmdLine : "");
    for (std::string argument; arguments >> argument;) {
        if (argument.compare(0, 10, "--backend=") == 0) backend = argument.substr(10);
        else if (argument == "--play-model") imports.play = true;
        else if (argument == "--model-smoke") imports.smoke = true;
        else if (argument == "--model-close-smoke") imports.smoke = imports.closeDuringUpload = true;
        else if (argument.compare(0, 8, "--model=") == 0) imports.path = argument.substr(8);
        else if (argument == "--vk-validation") validation = true;
        else if (argument == "--vulkan-smoke") smoke = true;
        else if (argument == "--fxaa" || argument == "--fxaa-low") {
            frameOptions.display.antiAliasing = DisplayAntiAliasing::FXAA;
            frameOptions.display.fxaaQuality = argument == "--fxaa-low" ? FxaaQuality::Low : FxaaQuality::High;
        }
        else if (argument == "--smaa") frameOptions.display.antiAliasing = DisplayAntiAliasing::SMAA;
        else if (argument == "--jitter-sequence") frameOptions.useHaltonJitter = true;
        else if (argument == "--taa") explicitUpscaler = UpscalerMode::NativeTaa;
        else if (argument == "--taau") explicitUpscaler = UpscalerMode::Taau;
        else if (argument.compare(0, 11, "--upscaler=") == 0) {
            const auto value = argument.substr(11);
            const char* names[] = {"spatial", "taa", "taau", "fsr", "dlss", "xess"};
            const auto match = std::find(std::begin(names), std::end(names), value);
            if (match == std::end(names)) Logger::Warn("Unknown upscaler: " + value);
            else explicitUpscaler = static_cast<UpscalerMode>(match - std::begin(names));
        }
        else if (argument == "--taa-demo") {
            sceneKind = ViewerSceneKind::Temporal;
            frameOptions.nativeTaa = true;
        }
        else if (argument == "--shadow-demo") sceneKind = ViewerSceneKind::Shadow;
        else if (argument == "--directional-fog-demo") {
            sceneKind = ViewerSceneKind::Shadow;
            frameOptions.froxelFog.enabled = true;
            frameOptions.froxelFog.directionalLighting.enabled = true;
            frameOptions.analyticFog.color = glm::vec3(0.f);
            frameOptions.analyticFog.extinction = .3f;
            frameOptions.analyticFog.maxDistance = 12.f;
        }
        else if (argument == "--froxel-fog-timing") {
            frameOptions.froxelFog.enabled = true;
            frameOptions.froxelFog.measureGpu = true;
        }
        else if (argument == "--froxel-fog-history") {
            frameOptions.froxelFog.enabled = true;
            frameOptions.froxelFog.temporal.enabled = true;
        }
        else if (argument == "--spot-shadow-demo") sceneKind = ViewerSceneKind::SpotShadow;
        else if (argument == "--local-light-fog-demo") {
            sceneKind = ViewerSceneKind::SpotShadow;
            frameOptions.froxelFog.enabled = true;
            frameOptions.froxelFog.localLighting.enabled = true;
            frameOptions.analyticFog.color = glm::vec3(0.f);
            frameOptions.analyticFog.extinction = .45f;
            frameOptions.analyticFog.maxDistance = 12.f;
        }
        else if (argument == "--point-shadow-demo") sceneKind = ViewerSceneKind::PointShadow;
        else if (argument == "--pbr-grid-demo") sceneKind = ViewerSceneKind::PbrGrid;
        else if (argument == "--local-fog-demo") {
            sceneKind = ViewerSceneKind::LocalFog;
            frameOptions.froxelFog.enabled = true;
            frameOptions.analyticFog.extinction = 0.f;
        }
        else if (argument == "--glass-demo") sceneKind = ViewerSceneKind::Glass;
        else if (argument == "--weighted-transparency-demo") sceneKind = ViewerSceneKind::WeightedTransparency;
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
        else if (argument == "--shadow-cascades=3") shadowOptions.cascadeCount = 3;
        else if (argument == "--shadow-cascades=4") shadowOptions.cascadeCount = 4;
        else if (argument == "--shadow-cascade-debug") shadowOptions.visualizeCascades = true;
        else if (argument == "--shadow-filter=hard") shadowOptions.filter = DirectionalShadowFilter::Hard;
        else if (argument == "--shadow-filter=3x3") shadowOptions.filter = DirectionalShadowFilter::PCF3x3;
        else if (argument == "--shadow-filter=5x5") shadowOptions.filter = DirectionalShadowFilter::PCF5x5;
        else if (argument.compare(0, 12, "--taa-debug=") == 0) {
            const std::string view = argument.substr(12);
            const char* names[] = {"final", "jitter", "velocity", "reprojection", "rejection", "clip", "weight"};
            const auto match = std::find(std::begin(names), std::end(names), view);
            if (match == std::end(names)) Logger::Warn("Unknown TAA debug view: " + view);
            else {
                frameOptions.nativeTaa = true;
                frameOptions.temporalDebug = static_cast<TemporalDebugView>(match - std::begin(names));
            }
        }
        else if (argument == "--bloom") frameOptions.bloom.enabled = true;
        else if (argument == "--dynamic-resolution") frameOptions.dynamicResolution.enabled = true;
        else if (argument.compare(0, 16, "--gpu-budget-ms=") == 0) {
            std::istringstream value(argument.substr(16));
            float budget = 0.f;
            if ((value >> budget) && value.eof() && std::isfinite(budget) && budget > 0.f)
                frameOptions.dynamicResolution.targetGpuMs = budget;
            else
                Logger::Warn("Expected a positive GPU budget in " + argument);
        }
        else if (argument.compare(0, 19, "--min-render-scale=") == 0) {
            std::istringstream value(argument.substr(19));
            float scale = 0.f;
            if ((value >> scale) && value.eof() && std::isfinite(scale) && scale > 0.f && scale <= 1.f)
                frameOptions.dynamicResolution.minimumScale = scale;
            else
                Logger::Warn("Expected --min-render-scale in (0, 1]. argument=" + argument);
        }
        else if (argument.compare(0, 15, "--render-scale=") == 0) {
            std::istringstream value(argument.substr(15));
            float scale = 0.f;
            if ((value >> scale) && value.eof() && std::isfinite(scale) && scale > 0.f && scale <= 1.f)
                frameOptions.renderScale = scale;
            else
                Logger::Warn("Expected --render-scale in (0, 1]. argument=" + argument);
        }
        else if (argument.compare(0, 7, "--msaa=") == 0) {
            const auto value = argument.substr(7);
            if (value == "1" || value == "2" || value == "4") {
                frameOptions.sceneSamples = static_cast<std::uint32_t>(value.front() - '0');
            } else {
                Logger::Warn("Expected --msaa=1, --msaa=2 or --msaa=4. argument=" + argument);
            }
        }
        else if (argument.compare(0, 11, "--exposure=") == 0) {
            std::istringstream value(argument.substr(11));
            float exposure = 0.0f;
            if ((value >> exposure) && value.eof() && std::isfinite(exposure) && exposure > 0.0f) {
                frameOptions.display.exposure = exposure;
            }
            else {
                Logger::Warn("Expected a positive exposure in " + argument);
            }
        }
    }
    if (explicitUpscaler) {
        frameOptions.upscaler = *explicitUpscaler;
        frameOptions.nativeTaa = false;
    }
    int result = 1;
    if (backend == "opengl") {
        result = runOpenGLViewer(rootPath, frameOptions, sceneKind, shadowOptions, imports);
    }
    else if (backend == "vulkan") {
#ifdef RENDER_ENGINE_VULKAN
        result = runVulkanViewer(rootPath, validation || smoke, smoke, frameOptions, sceneKind, shadowOptions, imports);
#else
        Logger::Error("Vulkan backend requires configuring with BUILD_VULKAN=ON.");
#endif
    }
    else {
        Logger::Error("Unknown rendering backend. backend=" + backend);
    }
    glfwTerminate();
    Logger::Info("RenderEngine shutdown.");
    Logger::Shutdown();
    return result;
}

static int runOpenGLViewer(const std::string& rootPath, RenderFrameOptions& frameOptions, ViewerSceneKind sceneKind,
    const ViewerShadowOptions& shadowOptions, const ViewerImportOptions& imports) {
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
    glfwSetMouseButtonCallback(window, mouse_button_callback);
    glfwSetScrollCallback(window, scroll_callback);
    glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
    glfwSwapInterval(1); // 启用垂直同步

        // 通过 GLAD 加载 OpenGL 函数指针
    // ---------------------------------------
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
            ", compute=" + (openGLRenderContext.computeCapabilities() ? "available" : "unavailable"));
    }
    EditorUI editorUI;
    if (!editorUI.initialize(window, glsl_version)) {
        Logger::Error("Failed to initialize EditorUI.");
        return 1;
    }

    // 清屏颜色属于窗口/应用状态，不属于 EditorUI。
    frameOptions.clearColor = glm::vec4(0.45f, 0.55f, 0.60f, 1.00f);


    auto screenQuad = createFullscreenQuad(openGLRenderContext);
    openGLRenderContext.windowsWidth = SRC_WIDTH;
    openGLRenderContext.windowsHeight = SRC_HEIGHT;
    AssetManager assetManager(openGLRenderContext, rootPath);
    std::shared_ptr<Shader> screenShader;
    Renderer renderer(openGLRenderContext, assetManager);
    int initialFramebufferWidth = 0;
    int initialFramebufferHeight = 0;
    glfwGetFramebufferSize(window, &initialFramebufferWidth, &initialFramebufferHeight);
    renderer.resize(initialFramebufferWidth, initialFramebufferHeight);

    std::string texturepath = rootPath + "/resources/textures/background.jpg";

    Scene scene("scene");
    ViewerModelImport loader(assetManager, scene, imports);
    MaterialTextures textures(assetManager, loader.queue());
    MaterialTextureAction textureAction;
    ViewerTemporalInput temporalInput;
    std::string shownDemoLabel;
    ViewerTemporalDemo demo;
    std::array<ViewerLightEmitter, 4> pointLights{};
    std::array<ViewerLightEmitter, 3> accentLights{};
    const bool temporalDemo = sceneKind == ViewerSceneKind::Temporal;
    if (temporalDemo) {
        glfwSetInputMode(window, GLFW_STICKY_KEYS, GLFW_TRUE);
        if (!demo.initialize(scene, assetManager)) {
            Logger::Error("Temporal demo geometry unavailable.");
            return 1;
        }
    } else if (sceneKind == ViewerSceneKind::Shadow) {
        const auto shadowDemo = addViewerShadowDemo(scene, assetManager, viewerShadowDemoOrigin, shadowOptions);
        if (!shadowDemo.caster) {
            Logger::Error("Directional shadow demo geometry unavailable.");
            return 1;
        }
        camera.setPosition(shadowDemo.cameraPosition);
        camera.setOrientation(-90.f, 0.f);
        glfwSetWindowTitle(window, "Render Engine | OpenGL | Directional shadows");
    } else if (sceneKind == ViewerSceneKind::SpotShadow) {
        const auto shadowDemo = addViewerSpotShadowDemo(scene, assetManager);
        if (!shadowDemo.caster) {
            Logger::Error("Spot shadow demo geometry unavailable.");
            return 1;
        }
        camera.setPosition(shadowDemo.cameraPosition);
        camera.setOrientation(-90.f, 0.f);
        glfwSetWindowTitle(window, "Render Engine | OpenGL | Spot shadows");
    } else if (sceneKind == ViewerSceneKind::PointShadow) {
        const auto shadowDemo = addViewerPointShadowDemo(scene, assetManager);
        if (!shadowDemo.caster) {
            Logger::Error("Point shadow demo geometry unavailable.");
            return 1;
        }
        camera.setPosition(shadowDemo.cameraPosition);
        camera.setOrientation(-90.f, 0.f);
        glfwSetWindowTitle(window, "Render Engine | OpenGL | Point shadows");
    } else if (sceneKind == ViewerSceneKind::PbrGrid || sceneKind == ViewerSceneKind::LocalFog) {
        const auto grid = addViewerPbrGrid(scene, assetManager);
        if (!grid) {
            Logger::Error("PBR sphere grid unavailable.");
            return 1;
        }
        if (sceneKind == ViewerSceneKind::LocalFog && !addViewerLocalFog(scene)) {
            Logger::Error("Local fog demo media unavailable.");
            return 1;
        }
        camera.setPosition(grid.cameraPosition);
        camera.setOrientation(-90.f, 0.f);
        frameOptions.clearColor = {.023f, .026f, .031f, 1.f};
        glfwSetWindowTitle(window, sceneKind == ViewerSceneKind::LocalFog
            ? "Render Engine | OpenGL | Local fog" : "Render Engine | OpenGL | PBR material spheres");
    } else if (sceneKind == ViewerSceneKind::Glass) {
        if (!addViewerGlassDemo(scene, assetManager)) {
            Logger::Error("Glass demo geometry unavailable.");
            return 1;
        }
        camera.setPosition(viewerGlassCameraPosition);
        camera.setOrientation(-90.f, 0.f);
        glfwSetWindowTitle(window, "Render Engine | OpenGL | Glass transmission");
    } else if (sceneKind == ViewerSceneKind::WeightedTransparency) {
        if (!addViewerWeightedTransparencyDemo(scene, assetManager)) {
            Logger::Error("Weighted transparency demo geometry unavailable.");
            return 1;
        }
        camera.setPosition({0.f, 0.f, 4.f});
        camera.setOrientation(-90.f, 0.f);
        glfwSetWindowTitle(window, "Render Engine | OpenGL | Weighted transparency");
    } else {
        textureAction.label = "Change Floor Texture";
        scene.setEnvironmentHdrPath("resources/textures/hdr/newport_loft.hdr");
        if (auto* floor = createViewerFloor(scene, assetManager))
            textureAction.target = MaterialTarget::capture(scene, *floor, MaterialScope::Instance);
        if (!addViewerBloomSample(scene, assetManager)) Logger::Warn("Viewer Bloom sample could not be created.");
        scene.AddLight(LightType::Direction, glm::vec3(-0.5f, -0.8f, -0.5f), glm::vec3(1.0f), 2.0f);
        pointLights = {
            addViewerPointLight(scene, assetManager, "Red Point Light",
                {0.f, 6.f, 5.f}, {1.f, 0.f, 0.f}, 1.f, 7.f, {6.f, 0.f, 0.f}),
            addViewerPointLight(scene, assetManager, "Green Point Light",
                {2.f, 1.f, -3.f}, {0.f, 1.f, 0.f}, 1.f, 4.f, {0.f, 4.5f, 0.f}),
            addViewerPointLight(scene, assetManager, "Blue Point Light",
                {3.f, 8.5f, 0.f}, {0.f, 0.f, 1.f}, 1.2f, 7.f, {0.f, 0.f, 9.2f}),
            addViewerPointLight(scene, assetManager, "White Point Light",
                {-8.f, 3.f, -1.f}, {1.f, 1.f, 1.f}, .9f, 5.f, {2.9f, 2.9f, 2.9f}),
        };
        accentLights = addViewerAccentLights(scene, assetManager);
    }

    ProjectDocument document(scene, assetManager, "viewer-" + std::to_string(static_cast<int>(sceneKind)));
    auto& history = document.history();
    const glm::vec3 outputLevels = openGLColorQuantizationLevels(GL_BACK_LEFT);
    std::uint32_t presentationFrame = 0;

    double previousAnimationTime = glfwGetTime();
    // 主循环
#ifdef __EMSCRIPTEN__
    EMSCRIPTEN_MAINLOOP_BEGIN
#else
    while (!glfwWindowShouldClose(window))
#endif
    {
        
        /////
        // 轮询 GLFW 事件并处理窗口尺寸与相机输入。
        // EditorUI 在自己的模块中处理 ImGui Frame；应用层这里只轮询 GLFW 事件并处理相机输入。
        glfwPollEvents();
        if (glfwGetWindowAttrib(window, GLFW_ICONIFIED) != 0)
        {
            processInput(window, false);
            glfwWaitEventsTimeout(0.01);
            continue;
        }
        loader.advance(scene, &document, &camera);
        if (textures.poll(scene, history)) frameOptions.resetMotionHistory = true;
        editorUI.beginFrame();

        // 绘制当前帧
        
        int display_w, display_h;
        glfwGetFramebufferSize(window, &display_w, &display_h);
        // 与 Vulkan 一样按当前物理帧缓冲同步，分配失败后下一帧可以重试。
        renderer.resize(display_w, display_h);
        glViewport(0, 0, display_w, display_h);
        const auto& clearColor = frameOptions.clearColor;
        glClearColor(clearColor.x * clearColor.w, clearColor.y * clearColor.w, clearColor.z * clearColor.w, clearColor.w);
        glClear(GL_COLOR_BUFFER_BIT);



        // 更新本帧时间
       // --------------------
        const auto currentAnimationTime = glfwGetTime();
        const float currentFrame = static_cast<float>(currentAnimationTime);
        deltaTime = currentFrame - lastFrame;
        lastFrame = currentFrame;
        frameOptions.time = lastFrame;
        // 处理输入
        // -----
        processInput(window, glfwGetWindowAttrib(window, GLFW_FOCUSED) == GLFW_TRUE);
        for (const auto& light : pointLights) light.syncLightPosition(scene);
        for (const auto& light : accentLights) light.syncLightPosition(scene);
        if (temporalDemo) {
            if (temporalInput.update(window, demo, scene, camera, !ImGui::GetIO().WantCaptureKeyboard))
                frameOptions.resetMotionHistory = true;
            const auto label = demo.playbackLabel();
            if (shownDemoLabel != label) {
                shownDemoLabel = label;
                glfwSetWindowTitle(window, ("Render Engine | OpenGL | " + label).c_str());
            }
        }
        scene.advanceModelPlaybacks(currentAnimationTime - previousAnimationTime);
        previousAnimationTime = currentAnimationTime;
        const auto frame = renderer.renderFrame(scene, camera, frameOptions);
        frameOptions.resetMotionHistory = false;
        glViewport(0, 0, display_w, display_h);

        glDisable(GL_DEPTH_TEST); // 绘制屏幕四边形时关闭深度测试，确保画面能够呈现。
        glDepthMask(GL_FALSE);
        glDisable(GL_CULL_FACE);
        if (!screenShader) {
            screenShader = assetManager.getShaderLibrary().getPassStrict(
                ShaderHandle(ShaderLibrary::ScreenShaderName()), ShaderPassType::Forward);
        }
        const bool showsFogSlice = frame.froxelDebugColor != nullptr;
        const auto* presentedColor = showsFogSlice ? frame.froxelDebugColor : frame.displayColor;
        const bool displayedFrame = presentedColor && screenShader && screenQuad && display_w > 0 && display_h > 0;
        const bool shaderDither = displayedFrame && frame.presentationDither && !showsFogSlice && outputLevels != glm::vec3(0.f);
        if (displayedFrame) {
            const ScopedOpenGLShaderDither dither(shaderDither);
            screenShader->use();
            screenShader->setInt("screenTexture", 0);
            screenShader->setVec3("outputQuantizationLevels", shaderDither ? outputLevels : glm::vec3(0.f));
            screenShader->setInt("ditherSeed", static_cast<int>(presentationFrame++ & 0x7fffffffu));
            openGLRenderContext.bindTexture2D(0, presentedColor);
            openGLRenderContext.draw(*screenQuad, 0, 6);
        }
        EditorPresentation presentation;
        if (displayedFrame) {
            presentation.content = EditorDisplayContent::Scene;
            if (showsFogSlice) presentation.content = EditorDisplayContent::FroxelSlice;
            else if (frame.exposure == ExposureStatus::DisplayDiagnostic)
                presentation.content = EditorDisplayContent::TemporalDiagnostic;
            presentation.dither = shaderDither;
        }
        ModelImportAction action{loader.status(), loader.busy(), loader.retryable()};
        editorUI.draw(renderer, scene, assetManager, frame, presentation, flyCamera.isLooking(),
            frameOptions, action, document, textures, textureAction);
        if (action.cancel) loader.cancel();
        else if (!action.selectedPath.empty()) loader.start(scene, std::move(action.selectedPath));
        else if (action.retry) loader.retry(scene);
        editorUI.render();

        glfwSwapBuffers(window);
        if (loader.presented(renderer.getRenderStats(), displayedFrame)) break;
    }
#ifdef __EMSCRIPTEN__
    EMSCRIPTEN_MAINLOOP_END;
#endif
    textures.cancel();
    loader.close();
    textures.poll(scene, history);
    return loader.succeeded() ? 0 : 1;
}

// 查询本帧 GLFW 按键状态并更新输入。
// ---------------------------------------------------------------------------------------------------------
static void processInput(GLFWwindow* window, bool inputAvailable)
{
    if (glfwGetKey(window, GLFW_KEY_ESCAPE) == GLFW_PRESS)
        glfwSetWindowShouldClose(window, true);

    const ImGuiIO& io = ImGui::GetIO();
    const bool wasLooking = flyCamera.isLooking();
    const bool looking = flyCamera.updateLookCapture(
        glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS, inputAvailable, io.WantCaptureMouse);
    if (looking != wasLooking) {
        glfwSetInputMode(window, GLFW_CURSOR, looking ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
    }
    if (!looking) return;

    // 捕获鼠标时 GLFW 会初始化虚拟光标，应在下次轮询事件前记录其起点。
    double x = 0.0;
    double y = 0.0;
    glfwGetCursorPos(window, &x, &y);
    flyCamera.sampleCursorPosition(x, y);

    // 编辑器只有在右键观察模式下才将 WASDQE 交给相机，避免与 UI 操作冲突。
    if (io.WantCaptureKeyboard) {
        return;
    }

    const auto axis = [window](int positive, int negative) {
        return static_cast<float>(glfwGetKey(window, positive) == GLFW_PRESS) -
            static_cast<float>(glfwGetKey(window, negative) == GLFW_PRESS);
    };
    flyCamera.move(glm::vec3(axis(GLFW_KEY_D, GLFW_KEY_A), axis(GLFW_KEY_Q, GLFW_KEY_E),
        axis(GLFW_KEY_W, GLFW_KEY_S)), deltaTime);
}

static void mouse_button_callback(GLFWwindow* window, int button, int action, int) {
    if (button != GLFW_MOUSE_BUTTON_RIGHT || action != GLFW_RELEASE) return;

    const bool wasLooking = flyCamera.isLooking();
    if (wasLooking && glfwGetWindowAttrib(window, GLFW_FOCUSED) == GLFW_TRUE &&
        glfwGetWindowAttrib(window, GLFW_ICONIFIED) == GLFW_FALSE) {
        double x = 0.0;
        double y = 0.0;
        glfwGetCursorPos(window, &x, &y);
        flyCamera.releaseLookCapture(x, y);
    } else {
        flyCamera.updateLookCapture(false, false, false);
    }
    if (wasLooking) glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
}


// GLFW 在鼠标滚轮滚动时调用此回调。
// ----------------------------------------------------------------------
void scroll_callback(GLFWwindow* window, double xoffset, double yoffset)
{
    // 交给 ImGui 的滚轮不再改变相机；右键观察模式下始终调节相机 FOV。
    if (flyCamera.isLooking() || !ImGui::GetIO().WantCaptureMouse) {
        flyCamera.scroll(static_cast<float>(yoffset));
    }
}
