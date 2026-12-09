#include <glad.h>
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Base/Logger.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Renderer/RenderQueue.h>
#include <RHI/OpenGL/OpenGLRenderContext.h>
#include <RHI/Vulkan/VulkanRenderContext.h>
#include "display_test_scene.h"
#define GLFW_INCLUDE_NONE
#include <glfw3.h>

#include <array>
#include <cmath>
#include <functional>
#include <iostream>
#include <stdexcept>

namespace {
using namespace realtimerenderingengine;
using Window = std::unique_ptr<GLFWwindow, decltype(&glfwDestroyWindow)>;
constexpr int extent = 64;
using FrameCallback = std::function<void()>;
using ReadPixel = std::function<glm::vec4(const Texture2D&, int, int)>;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Sample {
    glm::vec4 color{0.0f};
    glm::vec4 displayColor{0.0f};
    std::size_t visible = 0;
    bool picked = false;
};

std::array<Sample, 3> capture(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    Scene scene("GPU backend comparison");
    scene.createModel("tests/fixtures/packed.gltf", assets);
    require(!scene.getMeshNodes().empty(), "packed PBR fixture did not load");
    scene.AddLight(LightType::Direction, glm::vec3(0.0f, -.4f, -1.0f), glm::vec3(1.0f), 2.0f);
    scene.AddLight(LightType::Point, glm::vec3(-.3f, .4f, 1.5f), glm::vec3(.4f, .8f, .6f), .5f);
    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    auto& transform = scene.getRootChildren().front()->getTransform();
    RenderFrameOptions options;
    options.clearColor = glm::vec4(.03f, .07f, .11f, 1.0f);
    options.display.enabled = true;
    std::array<Sample, 3> samples;
    for (std::size_t index = 0; index < samples.size(); ++index) {
        transform.localScale.x = index == 1 ? -1.0f : 1.0f;
        transform.localPosition.x = index == 2 ? 30.0f : 0.0f;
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
    return samples;
}

std::array<glm::vec4, 2> captureDirect(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
    context.windowsWidth = context.windowsHeight = extent;
    AssetManager assets(context, ".");
    const auto model = assets.loadModelAsset("tests/fixtures/packed.gltf");
    require(model && !model->meshes.empty(), "host could not prepare the model asset");
    const auto& mesh = *model->meshes.front();
    DirectionLight sun(glm::vec3(0.0f, -.4f, -1.0f), glm::vec3(1.0f), 2.0f);
    PointLight lamp(glm::vec3(-.3f, .4f, 1.5f), glm::vec3(.4f, .8f, .6f), .5f);
    RenderFrameInput input;
    input.directionalLight = &sun;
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
    std::array<glm::vec4, 2> pixels;
    for (std::size_t index = 0; index < pixels.size(); ++index) {
        instance.worldMatrix[3].x = index == 0 ? 0.0f : 30.0f;
        beginFrame();
        const auto frame = renderer.renderFrame(input, camera, options);
        require(frame.color != nullptr, "host submission did not produce a frame");
        endFrame();
        pixels[index] = readPixel(*frame.color, extent / 2, extent / 2);
        const auto& stats = renderer.getRenderStats();
        require(stats.submittedItems == 1 && stats.shadowItems == 1, "host submission lost its geometry or shadow candidate");
        require(stats.visibleItems == (index == 0 ? 1 : 0), "host transform did not control culling");
    }
    require(glm::length(pixels[0] - options.clearColor) > .025f, "host geometry did not cover the sampled pixel");
    require(glm::length(pixels[1] - options.clearColor) < 1e-5f, "culled host geometry affected the frame");
    return pixels;
}

using FxaaSamples = std::array<std::array<glm::vec4, 6>, 2>;

FxaaSamples captureFxaa(RenderContext& context, const FrameCallback& beginFrame,
    const FrameCallback& endFrame, const ReadPixel& readPixel) {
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
    FxaaSamples samples;
    for (std::size_t mode = 0; mode < samples.size(); ++mode) {
        options.display.antiAliasing = mode == 0 ? DisplayAntiAliasing::None : DisplayAntiAliasing::FXAA;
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
    return samples;
}
} // namespace

int main() {
    if (!glfwInit()) return 1;
    Logger::Initialize("logs/backend-parity", false);
    int result = 0;
    try {
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
        glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
        Window glWindow(glfwCreateWindow(extent, extent, "OpenGL backend regression", nullptr, nullptr), glfwDestroyWindow);
        require(glWindow != nullptr, "OpenGL regression window creation failed");
        glfwMakeContextCurrent(glWindow.get());
        require(gladLoadGLLoader(reinterpret_cast<GLADloadproc>(glfwGetProcAddress)) != 0, "GLAD initialization failed");

        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        Window vkWindow(glfwCreateWindow(extent, extent, "Vulkan backend regression", nullptr, nullptr), glfwDestroyWindow);
        require(vkWindow != nullptr, "Vulkan regression window creation failed");
        std::uint32_t extensionCount = 0;
        const auto extensions = glfwGetRequiredInstanceExtensions(&extensionCount);
        require(extensions && extensionCount, "Vulkan surface extensions are unavailable");
        VulkanRenderContext vulkan;
        vulkan.initialize(std::vector<const char*>(extensions, extensions + extensionCount),
            [&](VkInstance instance, VkSurfaceKHR* surface) {
                return glfwCreateWindowSurface(instance, vkWindow.get(), nullptr, surface);
            }, true);
        OpenGLRenderContext gl;
        const auto readGL = [&](const Texture2D& texture, int x, int y) {
            std::array<glm::vec4, extent * extent> pixels;
            gl.bindTexture2D(0, &texture);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, pixels.data());
            require(glGetError() == GL_NO_ERROR, "OpenGL readback failed");
            return pixels[y * extent + x];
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
        const auto vulkanHost = captureDirect(vulkan, beginVulkan, endVulkan, readVulkan);
        for (std::size_t index = 0; index < openGLHost.size(); ++index) {
            const float delta = glm::length(openGLHost[index] - vulkanHost[index]);
            require(std::isfinite(delta) && delta < .025f, "direct submission differed between OpenGL and Vulkan");
        }
        const auto openGLFxaa = captureFxaa(gl, noop, noop, readGL);
        const auto vulkanFxaa = captureFxaa(vulkan, beginVulkan, endVulkan, readVulkan);
        for (std::size_t mode = 0; mode < openGLFxaa.size(); ++mode) {
            for (std::size_t i = 0; i < openGLFxaa[mode].size(); ++i) {
                require(glm::length(openGLFxaa[mode][i] - vulkanFxaa[mode][i]) < .025f,
                    "FXAA fixture differed between OpenGL and Vulkan");
            }
        }
        require(vulkan.validationErrors() == 0, "Vulkan validation reported errors");
        Logger::Info("OpenGL and Vulkan HDR and display pixels, FXAA, winding, culling and picking agree. Direct host submission passed.");
    }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    Logger::Shutdown();
    glfwTerminate();
    return result;
}
