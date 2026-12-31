#include <glad.h>
#include "mesh_upload_fixture.h"
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <Engine/Assets/AssetManager.h>
#include <Application/MaterialTextures.h>
#include <Application/ViewerMemory.h>
#include <Application/WorkbenchSelection.h>
#ifdef _WIN32
#include <share.h>
#endif
#include "mesh_primitives_fixture.h"
#include "mesh_editing_fixture.h"
#include "mesh_project_fixture.h"
#include "rigid_instancing_fixture.h"
#include "particle_fixture.h"
#include "velocity_binding_fixture.h"
#include "directional_cache_fixture.h"
#include "temporal_coverage_fixture.h"
#include <Application/ProjectDocument.h>
#include <Application/ProjectAnimation.h>
#include <sstream>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Assets/ModelLoadQueue.h>
#include <Engine/Assets/ShaderIncludes.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Renderer/SceneExtraction.h>
#include <Engine/Base/Camera.h>
#include <RHI/Shader.h>
#include <RHI/ShaderLayout.h>
#include <Engine/Base/Logger.h>
#include <Engine/Renderer/MaterialSystem.h>
#include <Engine/Renderer/DeformationDraw.h>
#include <Engine/Renderer/MeshPassPipeline.h>
#include <Engine/Renderer/FullscreenQuad.h>
#include <Engine/Renderer/IBLSystem.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Renderer/RenderQueue.h>
#include <Engine/Renderer/RenderQueueBuilder.h>
#include <Engine/Renderer/RenderTarget.h>
#include <Engine/Assets/MeshResource.h>
#include <Engine/RHI/OpenGL/OpenGLRenderContext.h>
#include "../src/Example/ViewerScene.h"
#include "../src/Example/ViewerModelImport.h"
#include "../src/Example/FlyCameraController.h"
#include "display_test_scene.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
namespace realtimerenderingengine::testing { void failNextStbAllocation(); }
#include <sstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <thread>
#include <utility>
#include <cmath>
using namespace realtimerenderingengine;
static unsigned int debugErrorCount = 0;

class FixedFrameGpuTimer final : public FrameGpuTimer {
public:
    explicit FixedFrameGpuTimer(double milliseconds) : milliseconds_(milliseconds) {}
    bool begin(std::uint64_t tag) override { tag_ = tag; return true; }
    void end(bool keep) override {
        if (keep) completed_ = FrameGpuTime{tag_, milliseconds_};
    }
    std::optional<FrameGpuTime> poll() override { return std::exchange(completed_, std::nullopt); }
private:
    std::uint64_t tag_ = 0;
    double milliseconds_;
    std::optional<FrameGpuTime> completed_;
};

struct UploadProbe {
    bool complete = false;
    bool failQuery = false;
    bool lost = false;
    bool delay = false;
    bool claimed = false;
    int destroyed = 0;
};

class ControlledUpload final : public TextureUpload {
public:
    ControlledUpload(std::unique_ptr<Texture2D> texture, UploadProbe& probe)
        : TextureUpload(std::move(texture)), probe_(probe) {}
    ~ControlledUpload() override {
        ++probe_.destroyed;
        probe_.claimed = !texture_;
    }
    bool ready() const override {
        if (std::exchange(probe_.delay, false)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (std::exchange(probe_.failQuery, false)) throw std::runtime_error("injected query failure");
        return probe_.complete;
    }
    bool deviceLost() const noexcept override { return probe_.lost; }
    std::size_t stagingBytes() const noexcept override { return 4; }
private:
    UploadProbe& probe_;
};

class FaultInjectingContext : public OpenGLRenderContext {
public:
    std::shared_ptr<FrameSubmission> batch;
    std::shared_ptr<const FrameSubmission> recordingSubmission() const override { return batch; }
    std::string failTexture;
    std::uint32_t failTextureWidth = 0; // 为零时匹配任意宽度。
    std::string failPass;
    std::string failPassTexture;
    std::uint32_t textureBindings = 0;
    void bindTexture(std::uint32_t slot, const Texture2D* texture, TextureKind kind) override {
        ++textureBindings;
        OpenGLRenderContext::bindTexture(slot, texture, kind);
    }
    bool bindPassTexture2D(std::uint32_t slot, const Texture2D& texture) override {
        if (!failPassTexture.empty() && texture.desc().debugName == failPassTexture) return false;
        return OpenGLRenderContext::bindPassTexture2D(slot, texture);
    }
    std::string failSampleTransition;
    unsigned int rejectedSampleTransitions = 0;
    int geometryUploadsBeforeFailure = -1;
    int textureUploadsBeforeFailure = -1;
    std::function<void()> afterGeometry, afterTexture;
    UploadProbe* nextProbe = nullptr;
    bool slowFailure = false;
    std::unique_ptr<TextureUpload> submitTexture(const TextureDesc& desc, const TextureUpload2D& data) override {
        if (std::exchange(slowFailure, false)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            return {};
        }
        if (auto* probe = std::exchange(nextProbe, nullptr))
            return std::make_unique<ControlledUpload>(createTexture(desc, &data), *probe);
        return OpenGLRenderContext::submitTexture(desc, data);
    }
    unsigned int beginCount = 0;
    unsigned int failedTextureCount = 0;
    unsigned int resolveAttempts = 0;
    bool failResolve = false;
    bool rejectFourSampleDepth = false;
    bool rejectFloatVelocityValidity = false;
    bool failResolveTransition = false;
    bool injectSceneError = false;
    bool throwNextSceneDraw = false;
    bool insideScenePass = false;
    bool rejectDirectionalCascadeTile = false;
    bool disableGpuTimer = false;
    std::optional<double> gpuTimeFixture;
    bool sawMultisampleShading = false;
    enum class VelocityFailure { None, Pipeline, TextureLayout, EndTransition };
    VelocityFailure velocityFailure = VelocityFailure::None;
    bool insideVelocityPass = false;
    unsigned int velocityPassEnds = 0;
    std::string unavailableProgram;
    enum class PassFailure { None, Draw, End };
    PassFailure passFailure = PassFailure::None;
    std::shared_ptr<Shader> watchedShader;
    bool insideWatchedPass = false;
    unsigned watchedEnds = 0;

    std::unique_ptr<FrameGpuTimer> createFrameGpuTimer() override {
        if (disableGpuTimer) return {};
        if (gpuTimeFixture) return std::make_unique<FixedFrameGpuTimer>(*gpuTimeFixture);
        return OpenGLRenderContext::createFrameGpuTimer();
    }

    std::unique_ptr<Shader> createShader(const std::string& name) override {
        if (!unavailableProgram.empty() && name == unavailableProgram) return nullptr;
        return OpenGLRenderContext::createShader(name);
    }

    void bindPipeline(GraphicsPipeline& pipeline) override {
        insideWatchedPass = watchedShader && pipeline.shader == watchedShader.get();
        OpenGLRenderContext::bindPipeline(pipeline);
    }

    void draw(const Geometry& geometry, std::uint32_t first, std::uint32_t count, PrimitiveTopology topology) override {
        if (insideWatchedPass && passFailure == PassFailure::Draw) {
            passFailure = PassFailure::None;
            throw std::runtime_error("injected draw failure");
        }
        OpenGLRenderContext::draw(geometry, first, count, topology);
    }

    bool supportsAttachmentSamples(TextureFormat format, TextureUsage usage, std::uint32_t samples) const override {
        if (rejectFourSampleDepth && format == TextureFormat::D24_UNorm_S8_UInt && samples == 4) return false;
        return OpenGLRenderContext::supportsAttachmentSamples(format, usage, samples);
    }

    std::unique_ptr<Texture2D> createTexture(const TextureDesc& desc,
        const TextureUpload2D* upload = nullptr) override {
        if (upload && textureUploadsBeforeFailure == 0) {
            textureUploadsBeforeFailure = -1;
            return nullptr;
        }
        if (upload && textureUploadsBeforeFailure > 0) --textureUploadsBeforeFailure;
        const bool matchesName = !failTexture.empty() && desc.debugName == failTexture;
        const bool matchesWidth = failTextureWidth == 0 || desc.width == failTextureWidth;
        if ((matchesName && matchesWidth) || (rejectFloatVelocityValidity &&
            desc.debugName == "scene/velocity:color1" && desc.format == TextureFormat::RG16_Float)) {
            ++failedTextureCount;
            return nullptr;
        }
        auto texture = OpenGLRenderContext::createTexture(desc, upload);
        if (upload && afterTexture) std::exchange(afterTexture, {})();
        return texture;
    }

    std::unique_ptr<Geometry> createGeometry(const GeometryDesc& desc,
        const void* vertices, const void* indices = nullptr) override {
        if (geometryUploadsBeforeFailure == 0) {
            geometryUploadsBeforeFailure = -1;
            return nullptr;
        }
        if (geometryUploadsBeforeFailure > 0) --geometryUploadsBeforeFailure;
        auto geometry = OpenGLRenderContext::createGeometry(desc, vertices, indices);
        if (afterGeometry) std::exchange(afterGeometry, {})();
        return geometry;
    }

    bool rejectClone = false;
    std::unique_ptr<Geometry> cloneGeometry(const Geometry& source, const VertexLayout& layout,
        const std::vector<VertexPatch>& patches) override {
        if (std::exchange(rejectClone, false)) return {};
        auto geometry = OpenGLRenderContext::cloneGeometry(source, layout, patches);
        if (afterGeometry) std::exchange(afterGeometry, {})();
        return geometry;
    }

    bool beginRendering(FrameBufferInfo& fbo) override {
        ++beginCount;
        if (rejectDirectionalCascadeTile && fbo.area.x > 0 && fbo.depthStencilAttachment.texture &&
            fbo.depthStencilAttachment.texture->desc().debugName == "shadow/directional-atlas:depth") return false;
        if (!failPass.empty() && !fbo.colorAttachments.empty() &&
            fbo.colorAttachments.front().texture->desc().debugName == failPass) {
            return false;
        }
        const bool started = OpenGLRenderContext::beginRendering(fbo);
        insideScenePass = started && !fbo.colorAttachments.empty() &&
            fbo.colorAttachments.front().texture->desc().debugName == "scene/hdr:color0";
        insideVelocityPass = started && !fbo.colorAttachments.empty() &&
            fbo.colorAttachments.front().texture->desc().debugName == "scene/velocity:color0";
        if (started && !fbo.colorAttachments.empty()) {
            const auto& color = fbo.colorAttachments.front().texture->desc();
            if (injectSceneError && color.debugName == "scene/hdr:color0") glEnable(GL_TEXTURE_2D);
            if (color.samples > 1 && glIsEnabled(GL_SAMPLE_SHADING)) sawMultisampleShading = true;
        }
        return started;
    }

    void drawIndexed(const Geometry& geometry, std::uint32_t first, std::uint32_t count, PrimitiveTopology topology) override {
        if (insideScenePass && std::exchange(throwNextSceneDraw, false))
            throw std::runtime_error("injected forward draw failure");
        if (insideVelocityPass && (velocityFailure == VelocityFailure::Pipeline || velocityFailure == VelocityFailure::TextureLayout)) {
            const auto failure = std::exchange(velocityFailure, VelocityFailure::None);
            if (failure == VelocityFailure::TextureLayout) throw std::logic_error("injected velocity sample layout failure");
            throw std::runtime_error("injected velocity pipeline creation failure");
        }
        OpenGLRenderContext::drawIndexed(geometry, first, count, topology);
    }

    void endRendering() override {
        insideScenePass = false;
        const bool failWatchedEnd = insideWatchedPass && passFailure == PassFailure::End;
        if (insideWatchedPass) ++watchedEnds;
        insideWatchedPass = false;
        const bool failTransition = insideVelocityPass && velocityFailure == VelocityFailure::EndTransition;
        if (insideVelocityPass) ++velocityPassEnds;
        insideVelocityPass = false;
        OpenGLRenderContext::endRendering();
        if (failWatchedEnd) {
            passFailure = PassFailure::None;
            throw std::runtime_error("injected end failure");
        }
        if (failTransition) {
            velocityFailure = VelocityFailure::None;
            throw std::runtime_error("injected velocity attachment end transition failure");
        }
    }

    std::function<void(const Texture2D&)> onBloomFirstSample;
    bool transitionTexture(const Texture2D& texture, TextureAccess access,
        const TextureSubresourceRange& range) override {
        if (onBloomFirstSample && access == TextureAccess::ShaderSample && texture.desc().debugName == "post/bloom-down-0:color0")
            onBloomFirstSample(texture);
        if (access == TextureAccess::ShaderSample && !failSampleTransition.empty() &&
            texture.desc().debugName == failSampleTransition) {
            ++rejectedSampleTransitions;
            return false;
        }
        return (!failResolveTransition || access != TextureAccess::ResolveSource) &&
            OpenGLRenderContext::transitionTexture(texture, access, range);
    }

    bool resolveColorsAndDepth(const FrameBufferInfo& source, const FrameBufferInfo& destination) override {
        ++resolveAttempts;
        return !failResolve && OpenGLRenderContext::resolveColorsAndDepth(source, destination);
    }

    bool resolveColors(const FrameBufferInfo& source, const FrameBufferInfo& destination) override {
        ++resolveAttempts;
        return !failResolve && OpenGLRenderContext::resolveColors(source, destination);
    }
};
static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

static void verifyFlyCamera() {
    Camera camera(glm::vec3(0.0f, 0.0f, 3.0f));
    FlyCameraController controller(camera);
    controller.move(glm::vec3(1.0f), 0.5f);
    require(glm::length(camera.position() - glm::vec3(.125f, .125f, 2.875f)) < 1e-5f,
        "fly camera changed its movement axes or frame-time clamp");
    controller.look(400.0f, 1000.0f);
    require(std::abs(camera.yaw() + 50.0f) < 1e-5f && camera.pitch() == 89.0f,
        "fly camera changed its sensitivity or pitch limit");
    controller.scroll(1000.0f);
    require(camera.verticalFov() == 1.0f, "fly camera lost its minimum field of view");
    controller.scroll(-1000.0f);
    require(camera.verticalFov() == 45.0f, "fly camera lost its maximum field of view");
    glm::vec3 rayOrigin, rayDirection;
    require(camera.getView(1.0f).screenRay(glm::vec2(32), glm::vec2(64), rayOrigin, rayDirection) &&
        glm::dot(camera.forward(), rayDirection) > .999f, "center ray did not follow the camera pose");

    Camera inputCamera;
    FlyCameraController input(inputCamera);
    require(!input.updateLookCapture(true, true, true) && !input.updateLookCapture(true, true, false),
        "a press that started in the UI transferred to the camera while held");
    input.updateLookCapture(false, true, false);
    require(input.updateLookCapture(true, true, false), "right-button press did not capture camera look");
    const auto startYaw = inputCamera.yaw();
    const auto startPitch = inputCamera.pitch();
    input.sampleCursorPosition(2000.0, -3000.0);
    input.sampleCursorPosition(2000.0, -3000.0);
    require(inputCamera.yaw() == startYaw && inputCamera.pitch() == startPitch,
        "capture baseline or a stationary cursor rotated the camera");
    require(input.updateLookCapture(true, true, true), "UI hover took over an active camera look gesture");
    input.sampleCursorPosition(2020.0, -3010.0);
    require(inputCamera.yaw() == startYaw + 2.0f && inputCamera.pitch() == startPitch + 1.0f,
        "captured cursor offset did not rotate the camera");
    require(!input.updateLookCapture(true, false, false) && !input.updateLookCapture(true, true, false),
        "held camera look resumed after focus loss without another press");
    input.sampleCursorPosition(6000.0, 2000.0);
    input.updateLookCapture(false, true, false);
    require(input.updateLookCapture(true, true, false), "camera look could not be captured again");
    input.sampleCursorPosition(9000.0, 4000.0);
    require(inputCamera.yaw() == startYaw + 2.0f && inputCamera.pitch() == startPitch + 1.0f,
        "cursor position from the previous capture affected the new capture");
    input.releaseLookCapture(9030.0, 4020.0);
    input.sampleCursorPosition(9190.0, 4020.0);
    require(!input.isLooking() && inputCamera.yaw() == startYaw + 5.0f && inputCamera.pitch() == startPitch - 1.0f,
        "right-button release lost its final offset or consumed motion after the gesture ended");
}
static std::string read(const char* path) {
    std::ifstream file(path); std::ostringstream stream; stream << file.rdbuf();
    require(file.good() || file.eof(), "shader file missing"); return stream.str();
}
struct RecoveryShaderSource {
    explicit RecoveryShaderSource(const char* label)
        : path(std::string("logs/material-regression/recover-") + label + "-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".frag") {}
    ~RecoveryShaderSource() { std::remove(path.c_str()); }
    void restore(const char* original) const {
        std::ofstream file(path, std::ios::binary);
        file << read(original);
        require(file.good(), "could not restore test shader");
    }
    std::string path;
};

static std::vector<glm::vec4> readColor(RenderContext& context, const Texture2D* texture) {
    require(texture != nullptr, "missing frame color texture");
    std::vector<glm::vec4> pixels(texture->width() * texture->height());
    context.bindTexture2D(0, texture);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, pixels.data());
    return pixels;
}

static void verifyPostProcessSampling(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    MeshAsset mesh;
    mesh.hasNormals = true;
    mesh.vertices = {
        {{.2f, -2.f, 0.f}, {0, 0, 1}, {}, {}, {}},
        {{2.f, -2.f, 0.f}, {0, 0, 1}, {}, {}, {}},
        {{2.f, 2.f, 0.f}, {0, 0, 1}, {}, {}, {}},
        {{.2f, 2.f, 0.f}, {0, 0, 1}, {}, {}, {}}
    };
    mesh.indices = {0, 1, 2, 0, 2, 3};
    for (const auto& vertex : mesh.vertices) mesh.localBounds.encapsulate(vertex.position);
    auto material = std::make_shared<MaterialAsset>();
    material->material.emissiveColor = glm::vec3(4.f, 2.f, 1.f);
    RenderFrameInput input;
    auto& instance = input.instances.emplace_back();
    instance.meshResource = mesh_test::upload(assets, "tests:post-process-edge", mesh);
    instance.materialAsset = material;
    instance.localBounds = mesh.localBounds;
    require(instance.meshResource != nullptr, "could not upload the asymmetric screen-edge fixture");

    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.display.enabled = true;
    const auto sceneHdr = readColor(context, renderer.renderFrame(input, camera, options).color);
    options.bloom.enabled = true;
    const auto composite = readColor(context, renderer.renderFrame(input, camera, options).color);
    require(composite != sceneHdr, "emissive edge did not produce a Bloom contribution");
    // 分离颜色和强度必须保持旧 HDR 颜色及其光晕。用二的幂避免换算舍入干扰。
    material->material.emissiveColor = glm::vec3(1.f, .5f, .25f);
    material->material.emissiveStrength = 4.f;
    require(readColor(context, renderer.renderFrame(input, camera, options).color) == composite,
        "emission multiplier changed the equivalent HDR or Bloom result");
    material->material.emissiveStrength = 0.f;
    const auto off = readColor(context, renderer.renderFrame(input, camera, options).color);
    options.bloom.enabled = false;
    require(off != sceneHdr && readColor(context, renderer.renderFrame(input, camera, options).color) == off,
        "zero emission left a visible glow");
    material->material.emissiveStrength = 4.f;
    require(readColor(context, renderer.renderFrame(input, camera, options).color) == sceneHdr,
        "emission multiplier did not restore the HDR result");
    options.bloom.enabled = true;
    // 合成写入失败必须放弃当前目标，归还宿主帧缓冲，并在下一帧重新完成合成。
    context.watchedShader = assets.getShaderLibrary().getPassStrict(
        ShaderHandle(std::string(ShaderLibrary::PostProcessShaderName()) + "/bloom"), ShaderPassType::Forward);
    for (const auto fault : {FaultInjectingContext::PassFailure::Draw, FaultInjectingContext::PassFailure::End}) {
        GLint before = 0, after = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &before);
        const auto ends = context.watchedEnds;
        context.passFailure = fault;
        const auto fallback = renderer.renderFrame(input, camera, options);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &after);
        require(context.passFailure == FaultInjectingContext::PassFailure::None && context.watchedEnds == ends + 1 &&
            before == after && readColor(context, fallback.color) == sceneHdr, "Bloom failure escaped its render scope");
        require(readColor(context, renderer.renderFrame(input, camera, options).color) == composite,
            "Bloom did not recover after an exception");
    }
    context.watchedShader.reset();
    // 依次拒绝读取场景自发光遮罩、最小降采样结果和最终升采样结果，验证三处故障都能回退到场景 HDR。
    for (const char* inputName : {"scene/hdr:color1", "post/bloom-down-4:color0", "post/bloom-up-0:color0"}) {
        const auto before = context.rejectedSampleTransitions;
        context.failSampleTransition = inputName;
        const auto rejected = readColor(context, renderer.renderFrame(input, camera, options).color);
        context.failSampleTransition.clear();
        require(context.rejectedSampleTransitions > before && rejected == sceneHdr,
            "missing Bloom pyramid input did not preserve scene HDR");
    }
    require(readColor(context, renderer.renderFrame(input, camera, options).color) == composite,
        "Bloom pyramid did not recover after a rejected input");
    options.effect = PostProcessEffect::Ripple;
    const auto bloomPixels = readColor(context, renderer.renderFrame(input, camera, options).color);
    const auto previousRejections = context.rejectedSampleTransitions;
    context.failSampleTransition = "post/bloom:color0";
    const auto fallback = renderer.renderFrame(input, camera, options);
    context.failSampleTransition.clear();
    require(context.rejectedSampleTransitions > previousRejections && fallback.color && fallback.displayColor &&
        fallback.color->desc().debugName == "post.ripple:color0", "Ripple skipped a usable scene after Bloom transition failed");
    const auto fallbackPixels = readColor(context, fallback.color);

    options.bloom.enabled = false;
    const auto ripple = renderer.renderFrame(input, camera, options);
    const auto ripplePixels = readColor(context, ripple.color);
    require(ripplePixels == fallbackPixels && ripplePixels != bloomPixels,
        "Ripple sampled an unprepared Bloom texture instead of scene HDR");

    const auto width = ripple.color->width();
    const auto height = ripple.color->height();
    const auto row = height / 2 * width;
    require(ripplePixels[row + width - 1].r > 3.f && std::abs(ripplePixels[row].r) < .001f,
        "Ripple sampled the bright screen edge from the opposite side");

    const auto leftPixelFromCenter = glm::vec2(.5f / width - .5f, (height / 2 + .5f) / height - .5f);
    options.time = (20.f * glm::length(leftPixelFromCenter) - 1.57079633f) / 5.f;
    const auto shifted = readColor(context, renderer.renderFrame(input, camera, options).color);
    require(shifted[row + width - 1].r > 3.f && std::abs(shifted[row].r) < .001f,
        "Ripple's linear filtering sampled the opposite screen edge");

    options.effect = PostProcessEffect::None;
    const auto sceneDisplay = readColor(context, renderer.renderFrame(input, camera, options).displayColor);
    options.bloom.enabled = true;
    context.failSampleTransition = "post/bloom:color0";
    const auto displayFallback = renderer.renderFrame(input, camera, options);
    context.failSampleTransition.clear();
    require(displayFallback.color && displayFallback.color->desc().debugName == "post/bloom:color0" &&
        readColor(context, displayFallback.displayColor) == sceneDisplay,
        "Tone Mapping did not fall back independently of the HDR output");

    Scene lampScene("Viewer point-light Bloom");
    const glm::vec3 blueLight(0.f, 0.f, 1.f);
    const auto lamp = addViewerPointLight(lampScene, assets, "Test Point Light",
        {1.f, 0.f, 0.f}, blueLight, 1.f, 4.f, {0.f, 0.f, 9.2f});
    const auto before = extractRenderFrameInput(lampScene);
    require(lamp.hasEmitter() && before.pointLights.size() == 1 && before.lightLifetime && before.lightLifetime->size() == 1,
        "Viewer point light did not create exactly one node light");
    auto* lampNode = lampScene.findNode(lamp.nodeId);
    const auto* lampLight = before.pointLights.front();
    require(lampNode && lampNode->getTransform().localPosition() == lampLight->getPosition() &&
        lampLight->getColor() == blueLight && !lampNode->getMeshes().front()->castShadows,
        "Viewer light emitter changed the point light's illumination");
    const auto oldPosition = lampLight->getPosition();
    lampNode->getTransform().setLocalPosition(glm::vec3(0.f));
    const auto after = extractRenderFrameInput(lampScene);
    require(after.pointLights.size() == 1 && after.pointLights.front()->getPosition() == glm::vec3(0.f) &&
        lampLight->getPosition() == oldPosition, "moving the Viewer emitter did not isolate the old light snapshot");

    options.clearColor = glm::vec4(.28f, .14f, .06f, 1.f);
    options.bloom.enabled = false;
    const auto lampWithoutBloom = readColor(context, renderer.renderFrame(lampScene, camera, options).color);
    options.bloom.enabled = true;
    const auto lampWithBloom = readColor(context, renderer.renderFrame(lampScene, camera, options).color);
    const auto lampCenter = row + width / 2;
    const auto outsideLamp = lampCenter + height / 8;
    const auto fartherFromLamp = lampCenter + height / 4;
    const auto core = lampWithoutBloom[lampCenter];
    require(core.b > 1.f && std::abs(core.r) < .001f && std::abs(core.g) < .001f,
        "Viewer lamp did not preserve its pure blue emission");
    const auto halo = lampWithBloom[outsideLamp].b - lampWithoutBloom[outsideLamp].b;
    const auto fartherHalo = lampWithBloom[fartherFromLamp].b - lampWithoutBloom[fartherFromLamp].b;
    require(halo > .01f && halo > fartherHalo, "Viewer lamp lost its fading Bloom halo");
    RecoveryShaderSource prefilterSource("scene-highlights");
    auto& shaders = assets.getShaderLibrary();
    shaders.registerPass(std::string(ShaderLibrary::PostProcessShaderName()) + "/scene-highlights",
        ShaderPassType::Forward, {"resources/shaders/fullscreen.vert", prefilterSource.path, ""});
    options.bloom.source = BloomSource::SceneHighlights;
    options.bloom.highlights = {0, 0};
    require(readColor(context, renderer.renderFrame(lampScene, camera, options).color) == lampWithoutBloom,
        "missing highlights prefilter did not return scene HDR");
    options.bloom.source = BloomSource::EmissiveMask;
    require(readColor(context, renderer.renderFrame(lampScene, camera, options).color) == lampWithBloom,
        "missing highlights prefilter disabled mask Bloom");
    prefilterSource.restore("resources/shaders/post_scene_highlights.frag");
    shaders.requestReload();
    options.bloom.source = BloomSource::SceneHighlights;
    require(readColor(context, renderer.renderFrame(lampScene, camera, options).color) != lampWithoutBloom,
        "scene highlights did not recover after shader reload");
}

static void verifyMaterialSnapshots(const std::shared_ptr<MeshResource>& geometry) {
    auto asset = std::make_shared<MaterialAsset>();
    asset->material.emissiveColor.r = .25f;
    const ShaderHandle originalShader("tests/snapshot-original", {"ORIGINAL_FEATURE"});
    asset->shader = originalShader;
    auto instance = std::make_shared<MaterialInstance>(asset);
    require(instance->overrides.set("emissive", glm::vec3(.75f, 0.f, 0.f)) &&
        instance->overrides.set("opacity", asset->material.opacity), "instance edit failed");
    RenderFrameInput input;
    RenderInstance draw;
    draw.meshResource = geometry;
    draw.materialAsset = asset;
    input.instances.assign(3, draw);
    input.instances.back().materialInstance = instance;

    RenderQueue first;
    RenderQueueBuilder builder;
    builder.build(input, CameraView{}, first);
    require(first.items.size() == 3 && first.opaqueOrder.size() == 3 && first.shadowOrder == first.opaqueOrder,
        "visible and shadow draws must share the same three records");
    std::shared_ptr<const Material> shared;
    std::shared_ptr<const Material> overridden;
    std::shared_ptr<const ShaderHandle> sharedShader;
    unsigned sharedCount = 0;
    for (const auto index : first.opaqueOrder) {
        const auto& item = first.items[index];
        require(item.shader().name == originalShader.name && item.shader().defines == originalShader.defines,
            "view snapshot omitted the resolved technique or its defines");
        if (item.materialInstance) {
            overridden = item.material;
        } else {
            if (!shared) shared = item.material;
            if (!sharedShader) sharedShader = item.shaderSelection;
            require(shared == item.material, "repeated material did not share its view snapshot");
            require(sharedShader && sharedShader == item.shaderSelection, "repeated draw duplicated its shader selection");
            ++sharedCount;
        }
    }
    for (const auto index : first.shadowOrder) {
        const auto& caster = first.items[index];
        if (!caster.materialInstance)
            require(caster.shaderSelection == sharedShader, "shadow draw lost the visible shader selection");
    }
    require(shared && overridden && shared != overridden && sharedCount == 2 &&
        shared->emissiveColor.r == .25f && overridden->emissiveColor.r == .75f,
        "shared asset or instance override published unexpected parameters");

    asset->material.opacity = .5f;
    asset->material.emissiveColor.r = .5f;
    const ShaderHandle nextShader("tests/snapshot-next", {"NEXT_FEATURE"});
    asset->shader = nextShader;
    RenderQueue next;
    builder.build(input, CameraView{}, next);
    require(shared->opacity == 1.f && shared->emissiveColor.r == .25f &&
        next.transparentOrder.size() == 2 && next.opaqueOrder.size() == 1 &&
        next.transparentItems()[0].material == next.transparentItems()[1].material &&
        next.transparentItems()[0].material->emissiveColor.r == .5f &&
        next.opaqueItems()[0].material->emissiveColor.r == .75f,
        "editing a source material changed a queued snapshot or did not update the next view");
    require(first.opaqueItems()[0].shader().name == originalShader.name &&
        first.shadowCasters()[0].shader().defines == originalShader.defines &&
        next.transparentItems()[0].shader().name == nextShader.name &&
        next.opaqueItems()[0].shader().defines == nextShader.defines,
        "editing a technique changed a queued shader choice or did not update the next view");
    require(instance->overrides.reset("opacity"), "opacity reset failed");
    RenderQueue inherited;
    builder.build(input, CameraView{}, inherited);
    require(inherited.transparentOrder.size() == 3 && inherited.shadowOrder.empty() &&
        next.opaqueItems()[0].material->opacity == 1.f, "reset did not reclassify the next snapshot");
    auto second = std::make_shared<MaterialAsset>();
    second->material.roughness = .125f;
    input.instances.front().materialInstance = instance;
    input.instances.front().materialAsset = second;
    input.instances.back().materialAsset.reset();
    builder.build(input, CameraView{}, inherited);
    require(inherited.opaqueOrder.size() == 1 && inherited.transparentOrder.size() == 2 &&
        inherited.opaqueItems()[0].material->roughness == .125f &&
        inherited.opaqueItems()[0].material->emissiveColor.r == .75f, "direct input reused the wrong base");
    for (const auto index : inherited.transparentOrder) {
        const auto& item = inherited.items[index];
        require(item.shader().name == nextShader.name && item.material->opacity == .5f, "instance lost its base shader");
    }
    std::cout << "Material snapshots: two shared draws, distinct override, edits visible on the next view\n";
}

static void verifyEquivalentInstances(const std::shared_ptr<MeshResource>& geometry,
    const MaterialTexture& texture, const MaterialTexture& otherTexture) {
    auto asset = std::make_shared<MaterialAsset>();
    RenderFrameInput input;
    const auto add = [&](MaterialTexture image, float rotation, float red) {
        auto instance = std::make_shared<MaterialInstance>(asset);
        MaterialUV uv;
        uv.rotation = rotation;
        require(instance->overrides.set("map.baseColor", image) &&
            instance->overrides.set("uv.baseColor", uv) &&
            instance->overrides.set("emissive", glm::vec3(red, .1f, .2f)), "instance setup failed");
        auto& draw = input.instances.emplace_back();
        draw.meshResource = geometry;
        draw.materialInstance = instance;
        return instance;
    };
    // 共面提交 A1、B、A2。共享快照不能把 A2 提前到 B 前面，改变等深片元归属。
    const auto a = add(texture, .0f, .3f);
    const auto b = add(otherTexture, .0f, .3f);
    const auto twin = add(texture, -.0f, .3f);
    const auto rotated = add(texture, .1f, .3f);
    const auto brighter = add(texture, .0f, .4f);
    RenderQueueBuilder builder;
    RenderQueue first;
    builder.build(input, CameraView{}, first);
    for (const auto items : {first.opaqueItems(), first.shadowCasters()}) {
        require(items.size() == 5 && items[0].materialInstance == a && items[1].materialInstance == b &&
            items[2].materialInstance == twin && items[3].materialInstance == rotated &&
            items[4].materialInstance == brighter, "equivalent instances lost identity or order");
        require(items[0].material == items[2].material && items[0].shaderSelection == items[2].shaderSelection &&
            items[0].material != items[1].material && items[0].material != items[3].material &&
            items[0].material != items[4].material, "snapshot reused across a texture, UV or color change");
    }
    RenderQueue next;
    // A1、A2 原本相邻时，它们可以共享绑定并合批，紧随的 B 仍须另绘。
    std::swap(input.instances[1], input.instances[2]);
    builder.build(input, CameraView{}, next);
    for (const auto items : {next.opaqueItems(), next.shadowCasters()}) {
        require(items.size() == 5 && items[0].materialInstance == a && items[1].materialInstance == twin &&
            items[2].materialInstance == b && items[0].material == items[1].material &&
            items[0].material != items[2].material, "adjacent equivalent draws lost their batch boundary");
    }
    std::swap(input.instances[1], input.instances[2]);
    asset->material.opacity = .5f;
    builder.build(input, CameraView{}, next);
    const auto glass = next.transparentItems();
    require(glass.size() == 5 && glass[0].materialInstance == a && glass[1].materialInstance == b &&
        glass[2].materialInstance == twin && glass[0].material == glass[2].material,
        "shared snapshots reordered equal-depth transparency");
    require(twin->overrides.reset("map.baseColor"), "texture reset failed");
    builder.build(input, CameraView{}, next);
    require(glass.size() == 5 && glass[0].material != glass[2].material && glass[0].material->diffuseMap == texture &&
        !glass[2].material->diffuseMap && first.opaqueItems()[2].material->diffuseMap == texture,
        "independent edit changed a sibling or a published snapshot");

    // 创建空实例不应拆散共享绑定，但显式写入空贴图仍是独立覆盖。
    input.instances.resize(3);
    input.instances[0].materialInstance.reset();
    input.instances[0].materialAsset = asset;
    input.instances[1].materialInstance = std::make_shared<MaterialInstance>(asset);
    auto cleared = std::make_shared<MaterialInstance>(asset);
    require(cleared->overrides.set("map.baseColor", MaterialTexture{}), "texture clear failed");
    input.instances[2].materialInstance = cleared;
    builder.build(input, CameraView{}, next);
    require(glass.size() == 3 && glass[0].material == glass[1].material && glass[1].material != glass[2].material,
        "empty instance or explicit null override lost its semantics");

    // 迁移可以保留旧 NaN。首分量相同的 NaN 不能吞掉后续分量的不同值。
    Material legacy;
    legacy.emissiveColor = glm::vec3(std::numeric_limits<float>::quiet_NaN(), .1f, .2f);
    MaterialOverrides x, y, z;
    x.capture("emissive", legacy);
    y.capture("emissive", legacy);
    legacy.emissiveColor.b = .3f;
    z.capture("emissive", legacy);
    require(!(x < y) && !(y < x) && x < z && !(z < x), "unstable legacy snapshot ordering");
}

static void verifyMeshRanges(FaultInjectingContext& context) {
    MeshAsset asset;
    asset.vertices = {{{0, 0, 0}}, {{1, 0, 0}}, {{0, 1, 0}}, {{1, 1, 0}}};
    asset.indices = {0, 1, 2, 2, 1, 3};
    asset.indexType = IndexType::UInt16;
    AssetManager assets(context, ".");
    auto resource = mesh_test::upload(assets, "two triangles", asset);
    require(resource && resource->indexType() == IndexType::UInt16 &&
        assets.getMeshResourceStats().gpuBufferBytes == 4 * sizeof(MeshVertex) + 12, "wrong compact mesh size");
    const auto shared = assets.loadProceduralMesh("two triangles", asset);
    require(shared && shared->resource == resource && assets.getMeshResourceStats().uploadCount == 1 &&
        assets.getMeshResourceStats().liveResources == 1, "procedural reuse duplicated GPU geometry");
    asset.indices.back() = 4;
    require(!mesh_test::upload(assets, "bad vertex", asset), "bad index accepted");
    asset.indices.pop_back();
    require(!mesh_test::upload(assets, "incomplete", asset), "incomplete triangle accepted");
    asset.vertices.resize(65537, asset.vertices.front());
    asset.indices.push_back(65536);
    require(!mesh_test::upload(assets, "overflow", asset), "16-bit index silently truncated");

    Scene scene("mesh ranges");
    auto node = std::make_unique<SceneNode>();
    auto slot = Mesh::fromAsset(shared);
    require(slot && slot->gpuResource() == resource.get() && !Mesh::fromAsset(shared, "missing"),
        "asset binding lost shared geometry or accepted an unknown primitive");
    node->addMesh(std::move(slot));
    auto& mesh = *node->getMeshes().front();
    mesh.range = MeshRange{0, 3};
    mesh.materialAsset = std::make_shared<MaterialAsset>();
    require(scene.attach(std::move(node)), "range scene attach failed");
    const auto first = extractRenderFrameInput(scene);
    mesh.range = MeshRange{3, 3};
    auto second = extractRenderFrameInput(scene, first);
    require(!second.instances.at(0).previousWorldMatrix &&
        extractRenderFrameInput(scene, second).instances.at(0).previousWorldMatrix,
        "range change reused motion or stable range lost motion");
    ++mesh.geometryRevision;
    require(!extractRenderFrameInput(scene, second).instances.at(0).previousWorldMatrix, "stale geometry pose");
    mesh.visible = false;
    require(extractRenderFrameInput(scene).instances.empty(), "hidden mesh submitted");
    mesh.visible = true;
    const auto maxIndex = (std::numeric_limits<std::uint32_t>::max)();
    for (MeshRange invalid : {MeshRange{6, 0}, MeshRange{1, 3}, MeshRange{0, 2},
        MeshRange{3, 6}, MeshRange{maxIndex, 3}, MeshRange{3, maxIndex}}) {
        mesh.range = invalid;
        require(extractRenderFrameInput(scene).instances.empty(), "invalid segment extracted");
        RenderInstance direct = second.instances.front();
        direct.range = invalid;
        second.instances.push_back(direct);
    }
    RenderQueue queue;
    RenderQueueBuilder{}.build(second, CameraView{}, queue);
    require(queue.stats.visibleTriangles == 1 && queue.stats.submittedItems == 1 &&
        queue.shadowOrder.size() == 1 && queue.opaqueOrder.size() == 1 && queue.opaqueItems()[0].range == MeshRange{3, 3},
        "direct segment validation or triangle accounting failed");
}

static void verifyExtractedInstanceKeys(const std::shared_ptr<MeshAsset>& geometry) {
    Scene scene("instance keys");
    const auto addNode = [&] {
        auto node = std::make_unique<SceneNode>("shared geometry");
        node->addMesh(std::make_unique<Mesh>());
        auto mesh = std::make_unique<Mesh>();
        mesh->source = geometry;
        node->addMesh(std::move(mesh));
        auto* mounted = node.get();
        require(scene.attach(std::move(node)), "could not mount instance key fixture");
        return mounted;
    };
    auto* first = addNode();
    auto* second = addNode();
    const InstanceKey a{first->getId(), 1}, b{second->getId(), 1};
    const auto keys = [&] {
        std::vector<InstanceKey> result;
        for (const auto& instance : extractRenderFrameInput(scene).instances) {
            require(instance.key.has_value(), "scene extraction omitted instance identity");
            result.push_back(*instance.key);
        }
        return result;
    };
    require(first->getId() != second->getId() && keys() == std::vector<InstanceKey>{a, b},
        "shared geometry or skipped submesh collapsed the instance keys");
    first->getTransform().setLocalPosition(glm::vec3(2.f, 0.f, 0.f));
    second->getTransform().setLocalPosition(glm::vec3(3.f, 0.f, 0.f));
    const auto previous = extractRenderFrameInput(scene);
    first->getMeshes().front()->source = geometry;
    const InstanceKey sibling{first->getId(), 0};
    require(!(sibling == a) && scene.reparent(first, second) && keys() == std::vector<InstanceKey>{b, sibling, a},
        "reparenting or enabling a sibling submesh changed an existing key");
    const auto current = extractRenderFrameInput(scene, previous);
    require(current.instances.size() == 3 && !previous.instances[0].previousWorldMatrix && !current.instances[1].previousWorldMatrix &&
        current.instances[0].previousWorldMatrix == previous.instances[1].worldMatrix &&
        current.instances[2].previousWorldMatrix == previous.instances[0].worldMatrix &&
        previous.instances[0].worldMatrix[3].x == 2.f && current.instances[2].worldMatrix[3].x == 5.f,
        "previous poses did not follow surviving instances across reparenting");
    const auto secondView = extractRenderFrameInput(scene, previous);
    require(secondView.instances[2].previousWorldMatrix == current.instances[2].previousWorldMatrix,
        "extracting for a second view advanced the previous pose");
    auto hostPrevious = previous;
    hostPrevious.instances[1].key.reset();
    hostPrevious.instances.push_back(previous.instances[0]);
    const auto unmatched = extractRenderFrameInput(scene, hostPrevious);
    require(!unmatched.instances[0].previousWorldMatrix && !unmatched.instances[2].previousWorldMatrix,
        "missing or ambiguous prior keys produced a previous pose");
    auto otherWorld = previous;
    otherWorld.historyKey = Scene("another world").getInstanceId();
    require(!extractRenderFrameInput(scene, otherWorld).instances[2].previousWorldMatrix,
        "an instance inherited a pose from another world");
    require(first->swapMeshes(0, 1) && keys() == std::vector<InstanceKey>{b, a, sibling} &&
        !first->swapMeshes(1, 3) && !first->swapMeshes(0, 0), "mesh reorder changed keys");
    const auto swapped = extractRenderFrameInput(scene, previous);
    require(swapped.instances[1].previousWorldMatrix == previous.instances[0].worldMatrix &&
        !swapped.instances[2].previousWorldMatrix, "reordered slot inherited sibling motion");
    scene.detach(first).reset();
    auto* replacement = addNode();
    require(replacement->getId() != a.node && keys() == std::vector<InstanceKey>{b, {replacement->getId(), 1}},
        "recreated instance reused a deleted key");
    require(!extractRenderFrameInput(scene, previous).instances.back().previousWorldMatrix,
        "recreated instance inherited a deleted pose");
}

class UniformUploadProbe {
public:
    explicit UniformUploadProbe(bool rejectFirst = false) : rejectFirst_(rejectFirst) {
        active_ = this;
        glad_glBufferSubData = upload;
    }
    ~UniformUploadProbe() {
        glad_glBufferSubData = nativeUpload_;
        active_ = nullptr;
    }
    unsigned calls = 0;

private:
    static inline UniformUploadProbe* active_ = nullptr;
    PFNGLBUFFERSUBDATAPROC nativeUpload_ = glad_glBufferSubData;
    bool rejectFirst_;

    static void APIENTRY upload(GLenum target, GLintptr offset, GLsizeiptr size, const void* data) {
        auto& probe = *active_;
        if (target == GL_UNIFORM_BUFFER) {
            ++probe.calls;
            // 仅首个 UBO 上传注入真实的 GL_INVALID_VALUE，不干扰其他缓冲。
            if (probe.rejectFirst_ && probe.calls == 1) offset = -1;
        }
        probe.nativeUpload_(target, offset, size, data);
    }
};

static void verifySceneErrorBoundary(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    const RenderFrameInput input;
    RenderFrameOptions options;
    require(renderer.renderFrame(input, camera, options).color, "scene framebuffer warmup failed");
    require(glGetError() == GL_NO_ERROR, "unexpected GL error before the scene boundary test");

    options.clearColor = glm::vec4(.1f, .2f, .3f, 1.0f);
    glEnable(GL_TEXTURE_2D); // 模拟宿主使用已缓存的帧缓冲绘制前，在核心模式下产生的 OpenGL 错误。
    const auto frame = renderer.renderFrame(input, camera, options);
    require(frame.color && glm::length(readColor(context, frame.color).front() - options.clearColor) < .001f,
        "a pending host GL error rejected a current scene frame");

    context.injectSceneError = true;
    const auto failed = renderer.renderFrame(input, camera, options);
    context.injectSceneError = false;
    require(!failed.color, "a current scene GL error was treated as a written frame");
    require(renderer.renderFrame(input, camera, options).color, "scene did not recover from an in-pass error");

    Scene scene("uniform upload failure");
    scene.createModel("tests/fixtures/red.gltf", assets);
    require(renderer.render(scene, camera, options) && renderer.getRenderStats().visibleItems == 1,
        "uniform upload failure fixture did not draw the default technique");
    GLint hostDrawFramebuffer = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &hostDrawFramebuffer);
    const glm::ivec4 hostViewport(3, 7, 21, 29);
    glViewport(hostViewport.x, hostViewport.y, hostViewport.z, hostViewport.w);
    {
        UniformUploadProbe reject(true);
        require(!renderer.render(scene, camera, options) && reject.calls != 0 &&
            renderer.getLastRenderGraphStats().failedPassCount == 1,
            "a rejected uniform upload did not fail its scene pass");
    }
    GLint drawFramebufferAfterFailure = 0;
    glm::ivec4 viewportAfterFailure{};
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFramebufferAfterFailure);
    glGetIntegerv(GL_VIEWPORT, &viewportAfterFailure.x);
    require(drawFramebufferAfterFailure == hostDrawFramebuffer && viewportAfterFailure == hostViewport,
        "a rejected uniform upload skipped scene pass cleanup");
    require(renderer.render(scene, camera, options) && renderer.getLastRenderGraphStats().failedPassCount == 0,
        "scene pass did not recover after a rejected uniform upload");
    // 驱动报错与绑定后抛异常是两条路径，后者也必须配对结束场景阶段。
    context.throwNextSceneDraw = true;
    require(!renderer.render(scene, camera, options) && !context.throwNextSceneDraw &&
        renderer.getLastRenderGraphStats().failedPassCount == 1, "forward exception produced a valid frame");
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFramebufferAfterFailure);
    glGetIntegerv(GL_VIEWPORT, &viewportAfterFailure.x);
    require(drawFramebufferAfterFailure == hostDrawFramebuffer && viewportAfterFailure == hostViewport &&
        !context.insideScenePass, "forward exception left scene framebuffer or viewport active");
    require(renderer.render(scene, camera, options), "scene did not recover after a forward exception");
    std::cout << "OpenGL uniform upload failure closed its scene pass and recovered on the next render\n";
}

static void verifyReplacedForwardVelocity(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    RecoveryShaderSource constant("velocity-forward");
    {
        std::ofstream file(constant.path);
        file << "#version 330 core\nlayout(location=0) out vec4 hdr; layout(location=1) out vec4 mask;\n"
                "void main(){ hdr=vec4(6,0,0,1); mask=vec4(0); }";
        require(file.good(), "could not write replacement forward shader");
    }
    assets.getShaderLibrary().registerPass(ShaderLibrary::DefaultLitShaderName(), ShaderPassType::Forward,
        {"resources/shaders/light_debug.vert", constant.path, ""});
    Renderer renderer(context, assets);
    Camera camera({0, 0, 3});
    RenderFrameOptions options;
    options.exportSceneVelocity = true;
    options.exportNormalRoughness = true;
    const auto frame = renderer.renderFrame(display_tests::createEdgeScene(assets), camera, options);
    require(frame.color && readColor(context, frame.color)[24 * frame.color->width() + 14].r == 6.f,
        "replacement forward program did not render its constant");
    require(!frame.sceneVelocity && !frame.sceneVelocityValidity && !frame.sceneNormalRoughness,
        "replacement forward colors were published as surface data");
    AssetManager velocityOnlyAssets(context, ".");
    velocityOnlyAssets.getShaderLibrary().registerPass(ShaderLibrary::DefaultLitShaderName(), ShaderPassType::Forward,
        {"resources/shaders/default_lit.vert", "resources/shaders/default_lit.frag", "", true});
    Renderer velocityOnlyRenderer(context, velocityOnlyAssets);
    auto legacyInput = display_tests::createEdgeScene(velocityOnlyAssets);
    legacyInput.historyKey = 1;
    options.exportDepthValidatedHistory = true;
    velocityOnlyRenderer.renderFrame(legacyInput, camera, options);
    const auto legacy = velocityOnlyRenderer.renderFrame(legacyInput, camera, options);
    require(legacy.color && legacy.reprojectedSceneHistory && legacy.sceneVelocityValidity &&
        legacy.sceneVelocityValidity->desc().format == TextureFormat::RGBA8_UNorm && !legacy.depthValidatedSceneHistory,
        "velocity-only shader published a depth-tested history or lost its original outputs");
    options.exportDepthValidatedHistory = false;

    AssetManager unavailable(context, ".");
    const ShaderHandle builtin(ShaderLibrary::DefaultLitShaderName());
    context.unavailableProgram = builtin.name + "#forward";
    require(unavailable.getShaderLibrary().getPassStrict(builtin, ShaderPassType::Forward, {"ENGINE_RIGID_VELOCITY"}) != nullptr,
        "could not prepare the standalone velocity variant");
    Renderer withoutForward(context, unavailable);
    options.clearColor = {.125f, .25f, .5f, 1.f};
    const auto skipped = withoutForward.renderFrame(display_tests::createEdgeScene(unavailable), camera, options);
    context.unavailableProgram.clear();
    require(skipped.color && readColor(context, skipped.color)[24 * skipped.color->width() + 14] == options.clearColor &&
        !skipped.sceneVelocity && !skipped.sceneVelocityValidity, "undrawn forward surface published velocity");
}

static void verifyMsaaRecovery(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    auto input = display_tests::createEdgeScene(assets);
    input.historyKey = 1;
    const int width = context.windowsWidth, height = context.windowsHeight;
    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    {
        Renderer historyRenderer(context, assets);
        RenderFrameOptions historyOptions;
        historyOptions.exportReprojectedHistory = true;
        historyRenderer.renderFrame(input, camera, historyOptions);
        const auto original = historyRenderer.renderFrame(input, camera, historyOptions);
        require(original.reprojectedSceneHistory && original.sceneVelocityValidity->desc().format == TextureFormat::RGBA8_UNorm,
            "missing original velocity attachment before depth request");
        historyOptions.exportDepthValidatedHistory = true;
        context.rejectFloatVelocityValidity = true;
        const auto extended = historyRenderer.renderFrame(input, camera, historyOptions);
        context.rejectFloatVelocityValidity = false;
        require(extended.color && extended.sceneVelocity && extended.sceneVelocityValidity && extended.reprojectedSceneHistory,
            "requesting validated depth lost the original velocity or raw reprojection");
        require(extended.sceneVelocityValidity->desc().format == TextureFormat::RGBA8_UNorm && extended.depthValidatedSceneHistory,
            "previous depth required a replacement velocity attachment");
    }
    RenderFrameOptions options;
    options.display.enabled = true;
    options.sceneSamples = 3;
    const auto invalid = renderer.renderFrame(input, camera, options);
    require(invalid.color && invalid.sceneSamples == 1 && invalid.sceneSampleFallback == SceneSampleFallback::InvalidRequest,
        "invalid sample count did not report the 1x fallback");
    options.sceneSamples = 1;
    const auto valid = renderer.renderFrame(input, camera, options);
    require(valid.color && valid.sceneSampleFallback == SceneSampleFallback::None,
        "valid 1x inherited the invalid request diagnostic on its cached target");
    options.exportSceneVelocity = true;
    const auto failuresBeforeVelocity = context.failedTextureCount;
    context.failTexture = "scene/velocity:color1";
    const auto missingVelocity = renderer.renderFrame(input, camera, options);
    require(context.failedTextureCount == failuresBeforeVelocity + 1 && missingVelocity.color && missingVelocity.displayColor &&
        !missingVelocity.sceneVelocity && !missingVelocity.sceneVelocityValidity, "partial velocity allocation damaged frame exports");
    context.failTexture.clear();
    const auto recoveredVelocity = renderer.renderFrame(input, camera, options);
    require(recoveredVelocity.sceneVelocity && recoveredVelocity.sceneVelocityValidity, "velocity allocation did not recover");
    options.exportNormalRoughness = true;
    context.failTexture = "scene/normal-roughness:color0";
    const auto beforeNormalFailure = context.failedTextureCount;
    const auto missingNormals = renderer.renderFrame(input, camera, options);
    require(context.failedTextureCount == beforeNormalFailure + 1 && !missingNormals.sceneNormalRoughness &&
        missingNormals.color && missingNormals.displayColor && missingNormals.sceneVelocity && missingNormals.sceneVelocityValidity,
        "normal allocation failure damaged independent outputs");
    context.failTexture.clear();
    require(renderer.renderFrame(input, camera, options).sceneNormalRoughness, "normal output did not recover");
    options.exportNormalRoughness = false;
    options.captureSceneHistory = true;
    require(renderer.renderFrame(input, camera, options).currentSceneHistory, "first history allocation failed");
    context.failTexture = "temporal/scene-history:color0";
    const auto beforeHistoryFailure = context.failedTextureCount;
    const auto missedHistory = renderer.renderFrame(input, camera, options);
    require(context.failedTextureCount == beforeHistoryFailure + 1 && !missedHistory.currentSceneHistory &&
        !missedHistory.previousSceneHistory && missedHistory.color && missedHistory.displayColor && missedHistory.sceneVelocity,
        "failed second history allocation damaged independent frame outputs");
    context.failTexture.clear();
    const auto freshHistory = renderer.renderFrame(input, camera, options);
    require(freshHistory.currentSceneHistory && !freshHistory.previousSceneHistory &&
        renderer.renderFrame(input, camera, options).previousSceneHistory, "history recovery consumed stale data");
    options.exportReprojectedHistory = true;
    context.failTexture = "temporal/reprojection:color0";
    const auto beforeReprojectionFailure = context.failedTextureCount;
    const auto missedReprojection = renderer.renderFrame(input, camera, options);
    require(context.failedTextureCount == beforeReprojectionFailure + 1 && !missedReprojection.reprojectedSceneHistory &&
        missedReprojection.currentSceneHistory && missedReprojection.previousSceneHistory &&
        missedReprojection.color && missedReprojection.displayColor, "reprojection target failure invalidated frame or stored history");
    context.failTexture.clear();
    require(renderer.renderFrame(input, camera, options).reprojectedSceneHistory, "reprojection target did not recover");
    options.exportReprojectedHistory = false;
    options.exportDepthValidatedHistory = true;
    context.failTexture = "temporal/depth-test:color0";
    const auto beforeDepthFailure = context.failedTextureCount;
    const auto failedTest = renderer.renderFrame(input, camera, options);
    require(context.failedTextureCount == beforeDepthFailure + 1 && !failedTest.depthValidatedSceneHistory &&
        failedTest.reprojectedSceneHistory && failedTest.color && failedTest.displayColor, "failed depth test damaged the raw reprojection");
    context.failTexture.clear();
    require(renderer.renderFrame(input, camera, options).depthValidatedSceneHistory, "depth test did not recover");
    options.exportDepthValidatedHistory = false;
    options.exportColorClippedHistory = true;
    context.failTexture = "temporal/color-clip:color0";
    const auto beforeClipFailure = context.failedTextureCount;
    const auto failedClip = renderer.renderFrame(input, camera, options);
    require(context.failedTextureCount == beforeClipFailure + 1 && !failedClip.colorClippedSceneHistory &&
        failedClip.depthValidatedSceneHistory && failedClip.color && failedClip.displayColor, "failed clip damaged previous stages");
    context.failTexture.clear();
    require(renderer.renderFrame(input, camera, options).colorClippedSceneHistory, "color clip did not recover");
    options.exportColorClippedHistory = false;
    options.exportTemporalResolve = true;
    input.instances.front().key = InstanceKey{1, 0};
    input.instances.front().previousWorldMatrix = input.instances.front().worldMatrix;
    require(renderer.renderFrame(input, camera, options).temporalResolvedHistory, "missing temporal seed");
    context.failTexture = "temporal/resolve:color1";
    const auto beforeResolveAllocation = context.failedTextureCount;
    const auto missedFeedback = renderer.renderFrame(input, camera, options);
    require(context.failedTextureCount == beforeResolveAllocation + 1 && !missedFeedback.temporalResolvedHistory &&
        !missedFeedback.temporalFeedback && missedFeedback.colorClippedSceneHistory && missedFeedback.color && missedFeedback.displayColor,
        "failed feedback state allocation published partial history or lost current outputs");
    context.failTexture.clear();
    const auto reseeded = renderer.renderFrame(input, camera, options);
    require(reseeded.temporalResolvedHistory && reseeded.reprojectedSceneHistory &&
        readColor(context, reseeded.temporalResolvedHistory) == readColor(context, reseeded.currentSceneHistory),
        "temporal resolve did not seed from current or lost independent raw reprojection after failure");
    const auto continued = renderer.renderFrame(input, camera, options);
    require(continued.colorClippedSceneHistory && continued.temporalFeedback &&
        readColor(context, continued.temporalFeedback)[24 * continued.temporalFeedback->width() + 14].g == 2.f,
        "temporal feedback did not accumulate the second sample after recovery");
    options.exportTemporalResolve = false;
    {
        Renderer foregroundRenderer(context, assets);
        RenderFrameOptions foregroundOptions;
        foregroundOptions.exportForegroundMotion = true;
        foregroundOptions.display.enabled = true;
        context.failTexture = "temporal/foreground-motion:color0";
        const auto before = context.failedTextureCount;
        const auto missing = foregroundRenderer.renderFrame(input, camera, foregroundOptions);
        require(context.failedTextureCount == before + 1 && !missing.foregroundMotion &&
            missing.sceneVelocity && missing.color && missing.displayColor, "nearest motion failure damaged the original motion or display");
        context.failTexture.clear();
        require(foregroundRenderer.renderFrame(input, camera, foregroundOptions).foregroundMotion, "nearest motion did not recover");
    }
    {
        Renderer nativeRenderer(context, assets);
        RenderFrameOptions native;
        native.upscaler = UpscalerMode::NativeTaa;
        native.display.enabled = true;
        native.bloom.enabled = true;
        native.clearColor = {.25f, .5f, .75f, .375f};
        context.failTexture = "temporal/scene-color:color0";
        const auto before = context.failedTextureCount;
        const auto fallback = nativeRenderer.renderFrame(input, camera, native);
        require(context.failedTextureCount == before + 1 && fallback.temporalResolvedHistory && !fallback.nativeTaaApplied &&
            fallback.color && fallback.displayColor,
            "failed TAA scene color did not leave current HDR and display available");
        context.failTexture.clear();
        const auto fallbackBloom = readColor(context, fallback.color);
        Renderer rawRenderer(context, assets);
        RenderFrameOptions raw = native;
        raw.upscaler = UpscalerMode::Spatial;
        raw.jitterPixels = fallback.jitterPixels;
        require(fallbackBloom == readColor(context, rawRenderer.renderFrame(input, camera, raw).color),
            "TAA fallback shifted the emissive mask relative to the raw HDR base");
        require(nativeRenderer.renderFrame(input, camera, native).nativeTaaApplied, "TAA scene color did not recover");
    }
    {
        Renderer debugRenderer(context, assets);
        RenderFrameOptions debug;
        debug.upscaler = UpscalerMode::NativeTaa;
        debug.display.enabled = true;
        debug.temporalDebug = TemporalDebugView::Weight;
        debug.clearColor = {.5f, .25f, 0.f, 1.f};
        const auto before = context.failedTextureCount;
        context.failTexture = "display/temporal-debug:color0";
        const auto fallback = debugRenderer.renderFrame(input, camera, debug);
        require(context.failedTextureCount == before + 1 && fallback.nativeTaaApplied && fallback.temporalFeedback &&
            std::abs(readColor(context, fallback.displayColor).front().r - (1.f - std::exp(-.5f * debug.display.exposure))) < .002f,
            "missing temporal debug target damaged the normal display");
        context.failTexture.clear();
        const auto recovered = debugRenderer.renderFrame(input, camera, debug);
        require(readColor(context, recovered.displayColor).front().r == 0.f, "temporal weight view did not recover");
        context.watchedShader = assets.getShaderLibrary().getPassStrict(
            ShaderHandle(ShaderLibrary::TemporalDebugShaderName()), ShaderPassType::Forward);
        float expectedSamples = 2.f;
        for (const auto fault : {FaultInjectingContext::PassFailure::Draw, FaultInjectingContext::PassFailure::End}) {
            const auto ends = context.watchedEnds;
            context.passFailure = fault;
            const auto failed = debugRenderer.renderFrame(input, camera, debug);
            ++expectedSamples;
            require(context.watchedEnds == ends + 1 && context.passFailure == FaultInjectingContext::PassFailure::None &&
                failed.color && failed.nativeTaaApplied && failed.temporalFeedback &&
                readColor(context, failed.temporalFeedback)[24 * failed.color->width() + 14].g == expectedSamples &&
                std::abs(readColor(context, failed.displayColor).front().r - (1.f - std::exp(-.5f * debug.display.exposure))) < .002f,
                "temporal debug exception interrupted the frame, its history or its render scope");
            const auto resumed = debugRenderer.renderFrame(input, camera, debug);
            ++expectedSamples;
            require(readColor(context, resumed.displayColor).front().r == 0.f &&
                readColor(context, resumed.temporalFeedback)[24 * resumed.color->width() + 14].g == expectedSamples,
                "temporal debug display or feedback did not continue after exception");
        }
        context.watchedShader.reset();
    }
    options.captureSceneHistory = false;
    using Failure = FaultInjectingContext::VelocityFailure;
    for (const auto failure : {Failure::Pipeline, Failure::TextureLayout, Failure::EndTransition}) {
        const auto ended = context.velocityPassEnds;
        context.velocityFailure = failure;
        const auto failedDraw = renderer.renderFrame(input, camera, options);
        require(context.velocityFailure == Failure::None && context.velocityPassEnds == ended + 1 &&
            !failedDraw.sceneVelocity && !failedDraw.sceneVelocityValidity &&
            failedDraw.displayColor && readColor(context, failedDraw.color)[24 * width + 14].r == 3.f &&
            readColor(context, failedDraw.displayColor)[24 * width + 14].r > 0.f, "velocity draw failure damaged the display chain");
        const auto retriedDraw = renderer.renderFrame(input, camera, options);
        require(retriedDraw.sceneVelocity && retriedDraw.sceneVelocityValidity, "velocity did not recover after draw failure");
    }
    options.exportSceneVelocity = false;
    options.sceneSamples = 4;
    context.rejectFourSampleDepth = true;
    const auto unsupported = renderer.renderFrame(input, camera, options);
    require(unsupported.color && unsupported.sceneSamples < 4 &&
        unsupported.sceneSampleFallback == SceneSampleFallback::UnsupportedAttachments,
        "unsupported depth sample count did not explain the requested tier fallback");
    options.sceneSamples = 2;
    const auto lowerTier = renderer.renderFrame(input, camera, options);
    require(lowerTier.color, "lower-tier probe lost scene HDR");
    options.sceneSamples = 4;
    context.failTexture = "scene/msaa:color1";
    const auto failuresBeforeMixedFallback = context.failedTextureCount;
    const auto mixedFallback = renderer.renderFrame(input, camera, options);
    if (lowerTier.sceneSamples == 2) {
        require(context.failedTextureCount == failuresBeforeMixedFallback + 1,
            "mixed fallback skipped the supported 2x target creation attempt");
    }
    require(mixedFallback.color && mixedFallback.sceneSamples == 1 &&
        mixedFallback.sceneSampleFallback == SceneSampleFallback::UnsupportedAttachments,
        "lower-tier failure replaced the reason for rejecting the requested tier");
    context.failTexture.clear();
    context.rejectFourSampleDepth = false;
    options.sceneSamples = 1;
    const auto single = renderer.renderFrame(input, camera, options);
    require(single.color && single.sceneSamples == 1 && single.sceneSampleFallback == SceneSampleFallback::None,
        "explicit 1x kept a previous fallback reason");
    options.sceneSamples = 4;
    // 首帧建立快门历史，第二帧验证真实 HDR 镜头输出。随后关闭快门，继续检查多重采样覆盖。
    auto shutter = options;
    shutter.effect = PostProcessEffect::ShutterBlur;
    shutter.time = 0.f;
    renderer.renderFrame(input, camera, shutter);
    shutter.time = 1.f / 60.f;
    const auto blurred = renderer.renderFrame(input, camera, shutter);
    require(blurred.sceneSamples > 1 && blurred.sceneDepthResolved &&
        blurred.color && blurred.hdrResourceName == "post.shutter", "MSAA preference suppressed shutter blur");
    const auto baseline = renderer.renderFrame(input, camera, options);
    require(baseline.color && baseline.displayColor, "MSAA did not produce a frame");
    if (baseline.sceneSamples == 1) return;

    const auto reference = readColor(context, baseline.color);
    require(std::any_of(reference.begin(), reference.end(), [](const glm::vec4& color) { return color.r > 1.0f; }),
        "MSAA coverage fixture did not draw geometry");
    const bool multisampleEnabled = glIsEnabled(GL_MULTISAMPLE);
    glDisable(GL_MULTISAMPLE);
    glSampleMaski(0, 0);
    glSampleCoverage(1.0f, GL_TRUE);
    glEnable(GL_SAMPLE_MASK);
    glEnable(GL_SAMPLE_COVERAGE);
    glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glEnable(GL_SAMPLE_ALPHA_TO_ONE);
    glMinSampleShading(1.0f);
    glEnable(GL_SAMPLE_SHADING);
    context.sawMultisampleShading = false;
    const auto sharedContext = renderer.renderFrame(input, camera, options);
    require(!context.sawMultisampleShading, "MSAA pass inherited the host's sample shading");
    require(sharedContext.sceneSamples == baseline.sceneSamples && readColor(context, sharedContext.color) == reference,
        "MSAA scene inherited the host's sample mask or coverage");
    GLint mask = -1;
    GLfloat coverage = 0.0f;
    GLfloat minSampleShading = 0.0f;
    GLboolean inverted = GL_FALSE;
    glGetIntegeri_v(GL_SAMPLE_MASK_VALUE, 0, &mask);
    glGetFloatv(GL_SAMPLE_COVERAGE_VALUE, &coverage);
    glGetFloatv(GL_MIN_SAMPLE_SHADING_VALUE, &minSampleShading);
    glGetBooleanv(GL_SAMPLE_COVERAGE_INVERT, &inverted);
    require(!glIsEnabled(GL_MULTISAMPLE) && glIsEnabled(GL_SAMPLE_MASK) && glIsEnabled(GL_SAMPLE_COVERAGE) &&
        glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE) && glIsEnabled(GL_SAMPLE_ALPHA_TO_ONE) &&
        mask == 0 && coverage == 1.0f && inverted, "MSAA pass did not restore the host's sample coverage state");
    require(glIsEnabled(GL_SAMPLE_SHADING) && minSampleShading == 1.0f,
        "MSAA pass did not restore the host's sample shading state");
    glDisable(GL_SAMPLE_MASK);
    glDisable(GL_SAMPLE_COVERAGE);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDisable(GL_SAMPLE_ALPHA_TO_ONE);
    glDisable(GL_SAMPLE_SHADING);
    glSampleMaski(0, ~0u);
    glSampleCoverage(1.0f, GL_FALSE);
    glMinSampleShading(0.0f);
    if (multisampleEnabled) glEnable(GL_MULTISAMPLE);

    options.sceneSamples = 1;
    require(renderer.renderFrame(input, camera, options).sceneSamples == 1, "single sample switch failed");
    // 在设备此前确实成功分配过的采样档位注入创建失败。
    options.sceneSamples = baseline.sceneSamples;
    context.failTexture = "scene/msaa:color1";
    const auto previousFailures = context.failedTextureCount;
    const auto fallback = renderer.renderFrame(input, camera, options);
    require(fallback.color && fallback.displayColor && fallback.sceneSamples == 1 &&
        fallback.sceneSampleFallback == SceneSampleFallback::TargetCreationFailed &&
        context.failedTextureCount > previousFailures, "partial MSAA allocation did not retain the single-sample scene");
    const auto failedAllocation = context.failedTextureCount;
    const auto cachedFallback = renderer.renderFrame(input, camera, options);
    require(cachedFallback.color && cachedFallback.sceneSampleFallback == SceneSampleFallback::TargetCreationFailed &&
        context.failedTextureCount == failedAllocation,
        "MSAA allocation fallback retried immediately at the same extent");
    context.failTexture.clear();

    renderer.resize(width + 13, height + 7);
    const auto recovered = renderer.renderFrame(input, camera, options);
    require(recovered.color && !recovered.previousStableView && recovered.viewHistoryStatus == ViewHistoryStatus::TargetChanged &&
        recovered.sceneSamples == baseline.sceneSamples &&
        recovered.sceneSampleFallback == SceneSampleFallback::None &&
        recovered.color->width() == width + 13 && recovered.color->height() == height + 7,
        "MSAA did not recover on resize");
    context.failTexture = "scene/hdr:color1";
    renderer.resize(width, height);
    const auto preserved = renderer.renderFrame(input, camera, options);
    require(preserved.color && preserved.previousStableView && preserved.sceneSamples == baseline.sceneSamples &&
        preserved.color->width() == width + 13 && preserved.color->height() == height + 7,
        "failed resize did not preserve the active scene and resolve attachments");
    context.failTexture.clear();
    options.viewId = {1, 1};
    const auto otherViewport = renderer.renderFrame(input, camera, options);
    require(otherViewport.color && !otherViewport.previousStableView, "resolve fixture did not seed a separate viewport");
    options.viewId = {};
    options.useHaltonJitter = true;
    const auto firstOffset = renderer.renderFrame(input, camera, options).jitterPixels;
    context.failResolve = true;
    const auto previousResolveAttempts = context.resolveAttempts;
    options.exportSceneDepth = true;
    const auto unwritten = renderer.renderFrame(input, camera, options);
    require(!unwritten.color && !unwritten.displayColor && !unwritten.sceneDepth && !unwritten.previousStableView &&
        unwritten.viewHistoryStatus == ViewHistoryStatus::NoOutput,
        "resolve failure published a stale frame");
    options.viewId = {1, 1};
    const auto unaffected = renderer.renderFrame(input, camera, options);
    require(unaffected.color && unaffected.previousStableView, "resolve failure invalidated another viewport");
    options.viewId = {};
    bool expectPreviousView = false;
    for (float clear : {.2f, .4f}) {
        options.clearColor = glm::vec4(clear, 0.0f, 0.0f, 1.0f);
        const auto singleSample = renderer.renderFrame(input, camera, options);
        require((singleSample.jitterPixels == firstOffset) == !expectPreviousView, "failed frame did not restart jitter");
        require(singleSample.previousStableView.has_value() == expectPreviousView &&
            singleSample.viewHistoryStatus == (expectPreviousView ? ViewHistoryStatus::Continuous : ViewHistoryStatus::PreviousFrameFailed),
            "incorrect camera history after resolve failure");
        expectPreviousView = true;
        require(singleSample.color && singleSample.displayColor && singleSample.sceneDepth && singleSample.sceneSamples == 1 &&
            singleSample.sceneSampleFallback == SceneSampleFallback::PreviousResolveFailed &&
            glm::length(readColor(context, singleSample.color).front() - options.clearColor) < .001f &&
            context.resolveAttempts == previousResolveAttempts + 1,
            "persistent resolve failure did not keep rendering new 1x frames");
    }
    context.failResolve = false;
    require(renderer.renderFrame(input, camera, options).sceneSamples == 1,
        "MSAA retried a failed resolve without a new sample request or size");

    options.sceneSamples = 1;
    require(renderer.renderFrame(input, camera, options).displayColor, "1x frame was lost while changing the request");
    options.sceneSamples = 4;
    require(renderer.renderFrame(input, camera, options).sceneSamples == baseline.sceneSamples,
        "MSAA did not recover after changing the sample request");

    const auto drawsBeforeTransitionFailure = context.resolveAttempts;
    context.failResolveTransition = true;
    const auto skippedResolve = renderer.renderFrame(input, camera, options);
    require(!skippedResolve.color && context.resolveAttempts == drawsBeforeTransitionFailure,
        "a failed resolve transition still executed the resolve pass");
    const auto afterTransitionFailure = renderer.renderFrame(input, camera, options);
    require(afterTransitionFailure.color && afterTransitionFailure.sceneSamples == 1 &&
        afterTransitionFailure.sceneSampleFallback == SceneSampleFallback::PreviousResolveFailed,
        "a skipped resolve pass did not fall back to 1x on the next frame");
    context.failResolveTransition = false;
    renderer.resize(width, height);
    require(renderer.renderFrame(input, camera, options).sceneSamples == baseline.sceneSamples,
        "MSAA did not recover from a failed resolve after resize");

    // 深度和两张颜色必须同帧发布。解析失败不能给雾效传入上一帧的附件。
    options.analyticFog.enabled = true;
    options.exportSceneDepth = true;
    const auto attempts = context.resolveAttempts;
    context.failResolve = true;
    const auto failedDepth = renderer.renderFrame(input, camera, options);
    context.failResolve = false;
    require(context.resolveAttempts == attempts + 1 && !failedDepth.color && !failedDepth.sceneDepth,
        "failed depth resolve published stale data");
    const auto retry = renderer.renderFrame(input, camera, options);
    require(retry.color && retry.sceneDepth && retry.sceneSamples == 1 && retry.sceneFog == SceneFogStatus::Analytic &&
        retry.sceneSampleFallback == SceneSampleFallback::PreviousResolveFailed, "depth resolve failure lost fog");
}

static void verifyUnsubmittedHistory(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    auto input = display_tests::createEdgeScene(assets);
    input.historyKey = 1;
    input.instances.front().key = InstanceKey{1,0};
    input.instances.front().previousWorldMatrix = input.instances.front().worldMatrix;
    Camera camera(glm::vec3(0,0,3));
    RenderFrameOptions options;
    options.upscaler = UpscalerMode::NativeTaa;
    options.exportColorClippedHistory = true;
    options.viewId = {49,1};
    context.batch = std::make_shared<FrameSubmission>();
    const auto first = renderer.renderFrame(input, camera, options);
    require(first.nativeTaaApplied && first.viewHistoryStatus == ViewHistoryStatus::FirstFrame, "missing first recorded frame");
    const auto firstJitter = first.jitterPixels;
    // 丢弃这个批次，再提交另一视口的批次。后者的成功不能确认前者的颜色、相机或采样序号。
    context.batch = std::make_shared<FrameSubmission>();
    ++options.viewId.slot;
    require(renderer.renderFrame(input, camera, options).nativeTaaApplied, "independent view lost temporal reconstruction");
    context.batch->submitted = true;
    context.batch = std::make_shared<FrameSubmission>();
    --options.viewId.slot;
    const auto retry = renderer.renderFrame(input, camera, options);
    require(retry.nativeTaaApplied && retry.viewHistoryStatus == ViewHistoryStatus::PreviousFrameNotSubmitted &&
        !retry.previousStableView && !retry.previousSampling && !retry.previousSceneHistory &&
        !retry.reprojectedSceneHistory && retry.jitterPixels == firstJitter &&
        readColor(context, retry.temporalResolvedHistory) == readColor(context, retry.currentSceneHistory),
        "unsubmitted batch supplied temporal history");
    context.batch->submitted = true;
    context.batch = std::make_shared<FrameSubmission>();
    const auto continued = renderer.renderFrame(input, camera, options);
    require(continued.nativeTaaApplied && continued.viewHistoryStatus == ViewHistoryStatus::Continuous &&
        continued.previousSampling && continued.jitterPixels != firstJitter && continued.reprojectedSceneHistory,
        "submitted batch did not supply temporal history");
    context.batch.reset();
}

static void verifySharedContextViewHistory(FaultInjectingContext& context) {
    const int width = context.windowsWidth, height = context.windowsHeight;
    AssetManager assets(context, ".");
    Renderer first(context, assets), second(context, assets);
    RenderFrameInput input;
    input.historyKey = 1;
    Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    const auto original = first.renderFrame(input, camera, options);
    require(original.color && !original.previousStableView, "missing first shared-context frame");
    second.resize(width + 33, height - 3);
    const auto independent = first.renderFrame(input, camera, options);
    require(independent.color && independent.color->width() == width && independent.previousStableView,
        "shared context dimensions hid a renderer's valid target");
    first.resize(width, height);
    const auto sameSize = first.renderFrame(input, camera, options);
    require(sameSize.color && sameSize.previousStableView && sameSize.previousStableView->viewProjection() == original.view.viewProjection(),
        "another renderer's resize interrupted the original viewport history");
    second.resize(width + 33, height - 3);
    first.resize(width + 33, height - 3);
    const auto resized = first.renderFrame(input, camera, options);
    require(resized.color && resized.color->width() == width + 33 && resized.color->height() == height - 3 &&
        !resized.previousStableView, "actual viewport resize retained camera history");
    first.resize(width, height);
}

static void verifyScaledTargetRecovery(FaultInjectingContext& context) {
    const int width = context.windowsWidth, height = context.windowsHeight;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    RenderFrameInput input;
    input.historyKey = 1;
    const Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.display.enabled = true;
    require(renderer.renderFrame(input, camera, options).color, "missing native scene target");

    const auto failures = context.failedTextureCount;
    context.failTexture = "scene/hdr:color1";
    options.renderScale = .67f;
    const auto preserved = renderer.renderFrame(input, camera, options);
    require(context.failedTextureCount == failures + 1 && preserved.color && preserved.displayColor &&
        preserved.sceneExtent == glm::ivec2(97, 61) && preserved.displayExtent == glm::ivec2(97, 61) &&
        preserved.viewHistoryStatus == ViewHistoryStatus::Continuous, "scale allocation failure changed the effective pair");
    context.failTexture.clear();
    const auto recovered = renderer.renderFrame(input, camera, options);
    require(recovered.color && recovered.displayColor && recovered.sceneExtent == glm::ivec2(65, 41) &&
        recovered.displayExtent == glm::ivec2(97, 61) && recovered.viewHistoryStatus == ViewHistoryStatus::TargetChanged,
        "scale allocation did not recover and reset history on the next frame");

    context.disableGpuTimer = true;
    options.dynamicResolution.enabled = true;
    const auto noTimer = renderer.renderFrame(input, camera, options);
    context.disableGpuTimer = false;
    require(noTimer.color && noTimer.displayColor && noTimer.sceneExtent == glm::ivec2(65, 41) &&
        noTimer.dynamicResolution.enabled && !noTimer.dynamicResolution.gpuTimingAvailable &&
        !noTimer.dynamicResolution.meanGpuMs && noTimer.dynamicResolution.targetScale == .67f,
        "unavailable GPU timing did not preserve the fixed scale");
    renderer.resize(width, height);
}

// CPU 参考直接在源纹素空间逐个求交。Tent 按中心两侧线性段的梯形面积积分。
static double ssaaWeight(int p, int dst, int internal, int display, SsaaFilter filter) {
    const double span = double(internal) / display;
    const double center = (dst + .5) * span;
    if (filter == SsaaFilter::Box)
        return std::max(0., std::min(p + 1., (dst + 1) * span) - std::max(double(p), dst * span));
    const auto at = [&](double x) { return 1. - std::abs(x - center) / span; };
    const auto area = [&](double l, double r) { return r > l ? (at(l) + at(r)) * .5 * (r - l) : 0.; };
    return area(std::max(double(p), center - span), std::min(p + 1., center)) +
        area(std::max(double(p), center), std::min(p + 1., center + span));
}

static void verifySsaaBloom(FaultInjectingContext& context) {
    const auto width = context.windowsWidth, height = context.windowsHeight;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    const Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.bloom.enabled = true;
    // 亮线占首层足迹的约 1/2、1/3 或 1/4。若先平均后提取，3 的辐亮度会低于阈值 2。
    options.bloom.highlights = {2.f, 0.f};
    auto material = std::make_shared<MaterialAsset>();
    material->material.diffuseColor = glm::vec3(0.f);
    material->material.emissiveColor = glm::vec3(3.f);
    bool ok = true;
    for (glm::ivec2 viewport : {glm::ivec2(32), glm::ivec2(33), glm::ivec2(33, 32), glm::ivec2(32, 33)}) {
        renderer.resize(viewport.x, viewport.y);
        const auto projection = camera.getView(float(viewport.x) / viewport.y).projection;
        const auto layerSize = viewport / 2;
        for (auto scale : {SsaaScale::Off, SsaaScale::OneAndHalf, SsaaScale::Double}) {
            if (viewport.x != viewport.y && scale != SsaaScale::Off) continue;
            options.ssaa.scale = scale;
            const auto raster = ssaaExtent(viewport, scale, 4096);
            const bool nativeOdd = scale == SsaaScale::Off && (viewport.x % 2 || viewport.y % 2);
            // 奇数视口额外覆盖末列和末行，检查半尺寸向下取整后的边界权重。
            for (bool vertical : {false, true}) for (int phase = 0; phase < (nativeOdd ? 5 : 4); ++phase) {
                const int display = vertical ? viewport.x : viewport.y;
                const int half = display / 2;
                const int side = vertical ? raster.x : raster.y;
                const int line = phase == 4 ? side - 1 : side / 2 + phase;
                MeshAsset mesh;
                mesh.hasNormals = true;
                const auto vertex = [&](int x, int y) {
                    MeshVertex v{};
                    v.position = {3.f * (2.f * x / raster.x - 1.f) / projection[0][0],
                        3.f * (2.f * y / raster.y - 1.f) / projection[1][1], 0.f};
                    v.normal = {0, 0, 1};
                    mesh.vertices.push_back(v);
                    mesh.localBounds.encapsulate(v.position);
                };
                const int left = vertical ? line : 0, right = vertical ? line + 1 : raster.x;
                const int bottom = vertical ? 0 : line, top = vertical ? raster.y : line + 1;
                vertex(left, bottom);
                vertex(right, bottom);
                vertex(right, top);
                vertex(left, top);
                mesh.indices = {0, 1, 2, 0, 2, 3};
                RenderFrameInput input;
                RenderInstance instance;
                instance.materialAsset = material;
                instance.localBounds = mesh.localBounds;
                instance.meshResource = mesh_test::upload(assets, "tests:ssaa-line/" + std::to_string(raster.x) + "x" + std::to_string(raster.y) +
                    (vertical ? "/v" : "/h") + std::to_string(phase), mesh);
                input.instances.push_back(instance);
                for (auto source : {BloomSource::EmissiveMask, BloomSource::SceneHighlights}) {
                    options.bloom.source = source;
                    std::vector<glm::vec4> layer;
                    context.onBloomFirstSample = [&](const Texture2D& t) { layer = readColor(context, &t); };
                    const auto frame = renderer.renderFrame(input, camera, options);
                    context.onBloomFirstSample = {};
                    require(frame.color && frame.appliedSsaa == scale && layer.size() == layerSize.x * layerSize.y,
                        "SSAA first Bloom layer missing or not on the display pyramid");
                    const auto image = readColor(context, frame.color);
                    double halo = 0., energy = 0., error = 0.;
                    for (int i = 0; i < display; ++i) {
                        // 排除亮线本身，只量中心截面上距离足迹超过两个显示像素的光晕。
                        if (std::abs(i + .5 - (line + .5) * display / side) > 2.)
                            halo += image[vertical ? viewport.y / 2 * viewport.x + i : i * viewport.x + viewport.x / 2].r;
                    }
                    for (int i = 0; i < half; ++i) {
                        const double value = layer[vertical ? layerSize.y / 2 * layerSize.x + i : i * layerSize.x + layerSize.x / 2].r;
                        energy += value;
                        const double brightness = source == BloomSource::EmissiveMask ? 3. : 1.;
                        const auto average = brightness * ssaaWeight(line, i, side, half, SsaaFilter::Box) * half / side;
                        error = std::max(error, std::abs(average - value));
                    }
                    std::cout << "SSAA Bloom " << viewport.x << "x" << viewport.y << " " << side << " " << vertical << " " << phase << " "
                        << int(source) << " energy=" << energy << " halo=" << halo << " boxError=" << error << std::endl;
                    // 原生双轴偶数尺寸保留旧十字核或四点提取，不能套用面积核参考。
                    if (scale != SsaaScale::Off || nativeOdd) ok &= halo > .001 && error < .0001;
                    else if (display == 32) ok &= halo > .001 && std::abs(energy -
                        (source == BloomSource::EmissiveMask ? 1.5 : .5)) < .0001;
                }
            }
        }
    }
    renderer.resize(width, height);
    require(ok, "Bloom lost a narrow source or applied threshold after footprint filtering");
}

static void verifySsaa(FaultInjectingContext& context) {
    const int oldWidth = context.windowsWidth, oldHeight = context.windowsHeight;
    require(ssaaExtent({1920, 1080}, SsaaScale::Double, 4096) == glm::ivec2(3840, 2160) &&
        ssaaExtent({1920, 1080}, SsaaScale::Double, 2048).x == 0 &&
        ssaaExtent({0x7fffffff, 1}, SsaaScale::Double, 0xffffffff).x == 0, "SSAA device or integer limit");
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    auto input = display_tests::createEdgeScene(assets);
    input.historyKey = 1;
    const Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.display.enabled = true;
    options.sceneSamples = 4;
    options.upscaler = UpscalerMode::Taau;
    options.renderScale = .67f;
    options.dynamicResolution.enabled = true;
    options.useHaltonJitter = true;
    options.jitterPixels = {.2f, -.3f};
    options.exportSceneDepth = options.exportSceneVelocity = true;
    options.exportOpaqueColor = true;
    options.clearColor = {.2f, .4f, .7f, 1.f};
    const auto original = renderer.renderFrame(input, camera, options);
    require(original.appliedUpscaler == UpscalerMode::Taau, "SSAA restoration fixture");

    // 在画面右侧加一块直达最末列的单显示像素棋盘，再加宽度不足一个显示像素的三角形。
    MeshAsset pattern;
    pattern.hasNormals = true;
    const auto vertex = [&](float x, float y) {
        MeshVertex v{};
        v.position = {(2.f * x / 97 - 1.f) * 3 / original.view.projection[0][0],
            (2.f * y / 61 - 1.f) * 3 / original.view.projection[1][1], 0.f};
        v.normal = {0.f, 0.f, 1.f};
        pattern.vertices.push_back(v);
        pattern.localBounds.encapsulate(v.position);
    };
    vertex(75, 15);
    vertex(75.9f, 15);
    vertex(80, 46);
    pattern.indices = {0, 1, 2};
    for (int y = 20; y < 40; ++y) for (int x = 85; x < 97; ++x) {
        if ((x + y) % 2) continue;
        const auto base = static_cast<std::uint32_t>(pattern.vertices.size());
        vertex(float(x), float(y));
        vertex(float(x + 1), float(y));
        vertex(float(x + 1), float(y + 1));
        vertex(float(x), float(y + 1));
        pattern.indices.insert(pattern.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }
    auto instance = input.instances.front();
    instance.meshResource = mesh_test::upload(assets, "tests:ssaa-checker", pattern);
    instance.localBounds = pattern.localBounds;
    input.instances.push_back(instance);
    for (auto scale : {SsaaScale::OneAndHalf, SsaaScale::Double}) {
        const auto expected = scale == SsaaScale::Double ? glm::ivec2(194, 122) : glm::ivec2(146, 92);
        options.ssaa.scale = scale;
        for (auto filter : {SsaaFilter::Box, SsaaFilter::Tent}) {
            options.ssaa.filter = filter;
            const auto f = renderer.renderFrame(input, camera, options);
            require(f.color && f.displayColor && f.opaqueColor && f.sceneDepth && f.sceneVelocity &&
                f.sceneExtent == expected && f.displayExtent == glm::ivec2(97, 61) &&
                f.opaqueColor->width() == expected.x && f.sceneDepth->height() == expected.y && f.sceneVelocity->width() == expected.x &&
                f.color->width() == 97 && f.color->height() == 61 && f.hdrResourceName == "post.ssaa" &&
                f.appliedSsaa == scale && f.ssaaFallback == SsaaFallback::None && f.sceneSamples == 1 &&
                !f.dynamicResolution.enabled && f.appliedUpscaler == UpscalerMode::Spatial && !f.nativeTaaApplied &&
                f.jitterPixels == glm::vec2(0) && f.view.projection == original.view.projection,
                "SSAA grid, conflicting option or display projection");
            const auto source = readColor(context, f.opaqueColor);
            const auto dest = readColor(context, f.color);
            const auto display = readColor(context, f.displayColor);
            double error = 0., toneError = 0.;
            int mixed = 0;
            for (int y = 0; y < 61; ++y) for (int x = 0; x < 97; ++x) {
                double value = 0., total = 0.;
                for (int v = 0; v < expected.y; ++v) {
                    const auto wy = ssaaWeight(v, y, expected.y, 61, filter);
                    if (wy <= 0) continue;
                    for (int u = 0; u < expected.x; ++u) {
                        const auto w = wy * ssaaWeight(u, x, expected.x, 97, filter);
                        value += w * source[v * expected.x + u].r;
                        total += w;
                    }
                }
                const auto red = dest[y * 97 + x].r;
                if (red > .21f && red < 2.99f) ++mixed;
                error = std::max(error, std::abs(value / total - red));
                // 非线性色调映射应当消费低通后的 HDR。直接在映射后平均会显著改变棋盘亮度。
                const auto mapped = 1. - std::exp(-options.display.exposure * value / total);
                toneError = std::max(toneError, std::abs(mapped - display[y * 97 + x].r));
            }
            std::cout << "SSAA " << expected.x << "x" << expected.y << " filter=" << int(filter)
                << " mixed=" << mixed << " maxError=" << error << " toneError=" << toneError << std::endl;
            require(toneError < .002 && std::abs(dest[20 * 97 + 96].r - dest[21 * 97 + 96].r) > .05,
                "SSAA lost checker border contrast or applied tone mapping before filtering");
            require(error < .0001 && mixed > 30 && std::abs(dest.back().r - .2f) < .00001,
                "SSAA low-pass disagrees with HDR coverage integral or lost the last pixel");
        }
    }

    // 97×61 下两档的规划峰值分别约 2.65 和 4.51 MiB。
    options.ssaa.budgetBytes = 3u << 20;
    auto fallback = renderer.renderFrame(input, camera, options);
    require(fallback.appliedSsaa == SsaaScale::OneAndHalf && fallback.ssaaFallback == SsaaFallback::Budget &&
        fallback.viewHistoryStatus == ViewHistoryStatus::TargetChanged, "SSAA lower budget rung");
    options.ssaa.budgetBytes = 1;
    fallback = renderer.renderFrame(input, camera, options);
    require(fallback.appliedSsaa == SsaaScale::Off && fallback.ssaaFallback == SsaaFallback::Budget &&
        fallback.sceneExtent == glm::ivec2(97, 61) && fallback.color && fallback.sceneSamples == 1, "SSAA native budget fallback");
    options.ssaa.budgetBytes = SsaaOptions{}.budgetBytes;
    context.failTexture = "post/ssaa:color0";
    fallback = renderer.renderFrame(input, camera, options);
    context.failTexture.clear();
    require(fallback.color && fallback.ssaaFallback == SsaaFallback::Allocation &&
        fallback.appliedSsaa == SsaaScale::Off && fallback.sceneExtent == glm::ivec2(97, 61), "SSAA output rollback");
    context.failTexture = "scene/hdr:color1";
    context.failTextureWidth = 194;
    fallback = renderer.renderFrame(input, camera, options);
    context.failTexture.clear();
    context.failTextureWidth = 0;
    require(fallback.color && fallback.appliedSsaa == SsaaScale::OneAndHalf &&
        fallback.ssaaFallback == SsaaFallback::Allocation && fallback.sceneExtent == glm::ivec2(146, 92),
        "SSAA scene transaction rollback");
    require(renderer.renderFrame(input, camera, options).appliedSsaa == SsaaScale::Double, "SSAA allocation recovery");
    options.ssaa.scale = SsaaScale::Off;
    const auto restored = renderer.renderFrame(input, camera, options);
    require(restored.appliedUpscaler == UpscalerMode::Taau && restored.dynamicResolution.enabled &&
        restored.sceneExtent == original.sceneExtent && restored.viewHistoryStatus == ViewHistoryStatus::TargetChanged &&
        !restored.previousStableView && restored.jitterPixels == original.jitterPixels && options.sceneSamples == 4,
        "SSAA did not restore the original preferences or reset history");

    options = {};
    options.depthOfField.enabled = options.depthOfField.exportCircleOfConfusion = true;
    options.depthOfField.focusMeters = .4f;
    options.depthOfField.fNumber = .7f;
    auto radius = [&](SsaaScale scale) {
        options.ssaa.scale = scale;
        const auto f = renderer.renderFrame(input, camera, options);
        require(f.color && f.circleOfConfusion && f.circleOfConfusion->width() == f.sceneExtent.x,
            "SSAA CoC attachment must use the lens grid");
        for (auto pixel : readColor(context, f.circleOfConfusion))
            if (std::abs(pixel.g - 3.f) < .01f) return pixel.r;
        return 0.f;
    };
    const float native = radius(SsaaScale::Off), doubled = radius(SsaaScale::Double);
    std::cout << "SSAA CoC display px " << native << " at 1x, " << doubled << " at 2x" << std::endl;
    require(native > .5f && std::abs(native - doubled) < .01f, "SSAA changed the display blur radius");
    renderer.resize(oldWidth, oldHeight);
    options.ssaa.scale = SsaaScale::Off;
    require(renderer.renderFrame(input, camera, options).color, "SSAA resize and exit");
}

static void verifyUpscaleHistoryRecovery(FaultInjectingContext& context) {
    const int width = context.windowsWidth, height = context.windowsHeight;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    auto input = display_tests::createEdgeScene(assets);
    input.historyKey = 1;
    const Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.display.enabled = true;
    options.renderScale = .67f;
    options.upscaler = UpscalerMode::NativeTaa;
    require(renderer.renderFrame(input, camera, options).nativeTaaApplied, "native fallback fixture did not seed");

    options.upscaler = UpscalerMode::Taau;
    const auto failures = context.failedTextureCount;
    context.failTexture = "temporal/resolve:color1";
    context.failTextureWidth = 97;
    const auto fallback = renderer.renderFrame(input, camera, options);
    require(context.failedTextureCount == failures + 1 && fallback.nativeTaaApplied && fallback.previousSceneHistory &&
        fallback.appliedUpscaler == UpscalerMode::NativeTaa && fallback.color->width() == 65 && fallback.displayColor->width() == 97 &&
        fallback.upscalerFallback == UpscalerFallback::HistoryTargetsUnavailable &&
        fallback.viewHistoryStatus == ViewHistoryStatus::Continuous, "display history allocation failed to retain native history");

    context.failPass = "temporal/scene-color:color0";
    const auto spatial = renderer.renderFrame(input, camera, options);
    require(spatial.color && spatial.displayColor && spatial.appliedUpscaler == UpscalerMode::Spatial &&
        spatial.upscalerFallback == UpscalerFallback::ReconstructionUnavailable,
        "two-stage upscaler fallback did not explain the final spatial result");
    context.failPass.clear();
    context.failTexture.clear();
    context.failTextureWidth = 0;
    const auto recovered = renderer.renderFrame(input, camera, options);
    require(recovered.appliedUpscaler == UpscalerMode::Taau && recovered.color->width() == 97 && !recovered.previousSceneHistory &&
        recovered.viewHistoryStatus == ViewHistoryStatus::ReconstructionChanged, "display history did not recover cleanly");

    input.historyKey = 0;
    options.renderScale = 1.f;
    const auto untracked = renderer.renderFrame(input, camera, options);
    require(untracked.color && untracked.displayColor && untracked.appliedUpscaler == UpscalerMode::Spatial &&
        untracked.upscalerFallback == UpscalerFallback::UntrackedWorld,
        "matching grids hid the final untracked-world fallback");

    input.historyKey = 1;
    options.renderScale = .67f;
    options.upscaler = UpscalerMode::Dlss;
    context.failPass = "temporal/scene-color:color0";
    const auto sdkFallback = renderer.renderFrame(input, camera, options);
    context.failPass.clear();
    require(sdkFallback.color && sdkFallback.displayColor && sdkFallback.requestedUpscaler == UpscalerMode::Dlss &&
        sdkFallback.requestedUpscalerAvailability == UpscalerAvailability::BackendUnsupported &&
        sdkFallback.appliedUpscaler == UpscalerMode::Spatial && sdkFallback.upscalerFallback == UpscalerFallback::ReconstructionUnavailable,
        "external request lost its support status or the final spatial fallback reason");
    renderer.resize(width, height);
}

static void verifyCancelledDynamicResize(FaultInjectingContext& context) {
    const int width = context.windowsWidth, height = context.windowsHeight;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    auto input = display_tests::createEdgeScene(assets);
    input.historyKey = 1;
    const Camera camera({0, 0, 3});
    RenderFrameOptions options;
    options.display.enabled = true;
    options.renderScale = .67f;
    options.upscaler = UpscalerMode::Taau;
    options.dynamicResolution = {true, .5f, 10.f};
    context.gpuTimeFixture = 20.0;
    const auto draw = [&] {
        // 两个 Viewer 都在提交本帧选项前同步物理帧缓冲尺寸。
        renderer.resize(97, 61);
        return renderer.renderFrame(input, camera, options);
    };
    for (int i = 0; i < 8; ++i) {
        const auto warmup = draw();
        require(warmup.color && warmup.sceneExtent == glm::ivec2(65, 41), "dynamic resize fixture cut before its window filled");
    }
    const auto failures = context.failedTextureCount;
    context.failTexture = "scene/hdr:color1";
    context.failTextureWidth = 59;
    const auto rejected = draw();
    require(context.failedTextureCount == failures + 1 && rejected.color && rejected.sceneExtent == glm::ivec2(65, 41) &&
        rejected.viewHistoryStatus == ViewHistoryStatus::Continuous && rejected.previousSceneHistory &&
        rejected.dynamicResolution.targetScale < options.renderScale, "failed dynamic allocation disturbed the active scale");

    context.failTexture.clear();
    context.failTextureWidth = 0;
    options.dynamicResolution.enabled = false;
    const auto cancelled = draw();
    context.gpuTimeFixture.reset();
    require(cancelled.color && cancelled.displayColor && cancelled.sceneExtent == glm::ivec2(65, 41) &&
        cancelled.viewHistoryStatus == ViewHistoryStatus::Continuous && cancelled.previousSceneHistory,
        "cancelled dynamic resize applied a stale scale and reset history");
    renderer.resize(width, height);
}

static void verifyUpscaleFeedbackRecovery(FaultInjectingContext& context) {
    const int width = context.windowsWidth, height = context.windowsHeight;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    auto input = display_tests::createEdgeScene(assets);
    input.historyKey = 1;
    auto& instance = input.instances.front();
    instance.key = InstanceKey{1, 0};
    instance.previousWorldMatrix = instance.worldMatrix;
    const Camera camera({0, 0, 3});
    RenderFrameOptions options;
    options.display.enabled = true;
    options.renderScale = .67f;
    options.upscaler = UpscalerMode::Taau;
    require(renderer.renderFrame(input, camera, options).temporalFeedback, "feedback recovery fixture did not seed");

    context.failPass = "temporal/resolve:color0";
    options.time = .02f;
    const auto failed = renderer.renderFrame(input, camera, options);
    context.failPass.clear();
    require(failed.color && failed.displayColor && failed.currentSceneHistory && !failed.temporalFeedback &&
        failed.viewHistoryStatus == ViewHistoryStatus::Continuous && failed.appliedUpscaler == UpscalerMode::Spatial,
        "feedback failure interrupted the current HDR or stable view");
    const auto failedJitter = failed.jitterPixels;

    options.time = .04f;
    const auto restored = renderer.renderFrame(input, camera, options);
    require(restored.appliedUpscaler == UpscalerMode::Taau && restored.previousStableView && restored.previousSampling &&
        restored.previousSampling->jitterPixels == failedJitter && restored.viewHistoryStatus == ViewHistoryStatus::Continuous &&
        restored.currentSceneHistory && restored.temporalResolvedHistory && restored.temporalFeedback,
        "continuous scene did not restart missing temporal feedback");
    require(readColor(context, restored.currentSceneHistory) == readColor(context, restored.temporalResolvedHistory),
        "feedback recovery did not start from the current reconstruction");
    renderer.resize(width, height);
}

static void verifyInitialSceneTargetRetry(FaultInjectingContext& context) {
    const int width = context.windowsWidth;
    const int height = context.windowsHeight;
    AssetManager assets(context, ".");
    {
        context.windowsWidth = context.windowsHeight = 0;
        Renderer unavailable(context, assets);
        Camera camera;
        const RenderFrameInput empty;
        require(!unavailable.renderFrame(empty, camera).color, "zero initial extent published a placeholder frame");
        unavailable.resize(width, height);
        require(unavailable.renderFrame(empty, camera).color, "first positive extent did not create a scene target");
    }
    const auto failures = context.failedTextureCount;
    context.failTexture = "scene/hdr:color1";
    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.display.enabled = true;
    options.clearColor = glm::vec4(.125f, .25f, .5f, 1.0f);
    const RenderFrameInput input;
    require(context.failedTextureCount == failures + 1 && !renderer.renderFrame(input, camera, options).color,
        "the initial scene attachment failure did not leave an empty frame");
    context.failTexture.clear();

    renderer.resize(width, height);
    const auto recovered = renderer.renderFrame(input, camera, options);
    require(recovered.color && recovered.displayColor && recovered.color->width() == width &&
        recovered.color->height() == height &&
        glm::length(readColor(context, recovered.color).front() - options.clearColor) < .001f,
        "retrying the original extent did not produce a current HDR and display frame");

    const auto leasedTargets = renderer.getRenderTargetPoolStats().inUseTargets;
    require(leasedTargets != 0, "the display pass did not retain a transient target");
    renderer.resize(width, height);
    require(renderer.getRenderTargetPoolStats().inUseTargets == leasedTargets,
        "synchronizing an already valid extent released the current frame's targets");
}

static void verifySmaaFallback(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    const auto input = display_tests::createEdgeScene(assets);
    require(input.instances.front().meshResource != nullptr, "SMAA fallback fixture could not upload geometry");
    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.display.enabled = true;
    options.clearColor = glm::vec4(.025f, .025f, .025f, 1.f);
    const auto baseline = renderer.renderFrame(input, camera, options);
    const auto display = readColor(context, baseline.displayColor);
    const auto hdr = readColor(context, baseline.color);

    options.display.antiAliasing = DisplayAntiAliasing::SMAA;
    const auto failures = context.failedTextureCount;
    context.failTexture = "display/smaa-weights:color0";
    const auto fallback = renderer.renderFrame(input, camera, options);
    context.failTexture.clear();
    // 缺失权重时，邻域混合须回退到本帧色调映射。
    require(context.failedTextureCount == failures + 1 && readColor(context, fallback.displayColor) == display &&
        readColor(context, fallback.color) == hdr, "SMAA target failure did not preserve HDR and tone mapping");
    const auto recovered = renderer.renderFrame(input, camera, options);
    require(readColor(context, recovered.displayColor) != display && readColor(context, recovered.color) == hdr,
        "SMAA did not recover its display pass");
}

static void verifyFxaa(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    const auto input = display_tests::createEdgeScene(assets);
    require(input.instances.front().meshResource != nullptr, "FXAA fixture could not upload geometry");
    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.clearColor = glm::vec4(.025f, .025f, .025f, 1.0f);
    options.display.enabled = true;

    RecoveryShaderSource fxaaSource("fxaa");
    auto& shaders = assets.getShaderLibrary();
    shaders.registerPass(ShaderLibrary::FxaaShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", fxaaSource.path, ""});

    const auto referenceFrame = renderer.renderFrame(input, camera, options);
    const auto reference = readColor(context, referenceFrame.displayColor);
    const auto referenceHdr = readColor(context, referenceFrame.color);
    const auto passCount = renderer.getLastRenderGraphStats().passCount;
    const auto width = referenceFrame.displayColor->width();
    const auto height = referenceFrame.displayColor->height();
    // 色调映射从池中借用一张 RGBA16F 图像，场景 HDR 与深度附件在池外单独持有。
    const size_t displayTargetBytes = static_cast<size_t>(width) * height * 8;
    const auto& pool = renderer.getRenderTargetPoolStats();
    require(pool.estimatedInUseBytes == displayTargetBytes && pool.peakEstimatedInUseBytes == displayTargetBytes &&
        pool.estimatedBytes == displayTargetBytes, "tone mapping pool byte estimate is incorrect");
    options.display.antiAliasing = DisplayAntiAliasing::FXAA;
    const auto unavailable = renderer.renderFrame(input, camera, options);
    require(readColor(context, unavailable.displayColor) == reference &&
        renderer.getLastRenderGraphStats().passCount == passCount, "unavailable FXAA did not preserve tone mapping");

    fxaaSource.restore("resources/shaders/display_fxaa.frag");
    shaders.requestReload();
    const auto filteredFrame = renderer.renderFrame(input, camera, options);
    const auto filtered = readColor(context, filteredFrame.displayColor);
    require(pool.estimatedInUseBytes == 2 * displayTargetBytes && pool.peakEstimatedInUseBytes == pool.estimatedInUseBytes,
        "FXAA did not account for two simultaneous display targets");
    require(readColor(context, filteredFrame.color) == referenceHdr &&
        renderer.getLastRenderGraphStats().passCount == passCount + 1, "FXAA recovery changed HDR or omitted its display pass");
    unsigned int smoothedTriangle = 0;
    unsigned int smoothedRod = 0;
    for (std::uint32_t y = 1; y + 1 < height; ++y) {
        for (std::uint32_t x = 1; x + 1 < width; ++x) {
            const auto index = y * width + x;
            const auto center = reference[index];
            const bool flat = reference[index - 1] == center && reference[index + 1] == center &&
                reference[index - width] == center && reference[index + width] == center;
            if (flat) require(filtered[index] == center, "FXAA changed a flat color");
            if (glm::length(filtered[index] - center) > .01f) {
                if (x < width / 2) ++smoothedTriangle;
                else ++smoothedRod;
            }
        }
    }
    require(smoothedTriangle > 5 && smoothedRod > 5, "FXAA did not affect both the diagonal edge and thin rod");

    options.bloom.enabled = true;
    // 仅处理 HDR 的泛光链无法复用缓存的两个 RGBA16F 显示目标。
    options.display.enabled = false;
    require(renderer.renderFrame(input, camera, options).color, "HDR-only Bloom frame missing");
    // 64² 合成时同时借用 32² 重建和 64² 输出；返回后仅保留输出。
    // 缓存中还有两组 32/16/8/4 级别、一个 2² 末级，以及先前的两个显示目标。
    const size_t bloomOutputBytes = 64u * 64 * 16;
    const size_t pyramidBytes = (2u * (32*32 + 16*16 + 8*8 + 4*4) + 2*2) * 16;
    require(width == 64 && height == 64 && pool.estimatedInUseBytes == bloomOutputBytes &&
        pool.peakEstimatedInUseBytes == bloomOutputBytes + 32u * 32 * 16 &&
        pool.estimatedBytes == bloomOutputBytes + pyramidBytes + 2 * displayTargetBytes,
        "Bloom lease intervals or cached attachment byte counts are incorrect");
    options.display.enabled = true;
    renderer.resize(73, 57);
    require(pool.estimatedInUseBytes == 0 && pool.peakEstimatedInUseBytes == 0 && pool.estimatedBytes == 0,
        "resize did not reset the pool byte counters");
    context.failTexture = "display/fxaa:color0";
    const auto failed = context.failedTextureCount;
    const auto fallback = renderer.renderFrame(input, camera, options);
    require(context.failedTextureCount == failed + 1 && fallback.color && fallback.displayColor &&
        fallback.color->desc().debugName == "post/bloom:color0" &&
        fallback.displayColor->width() == 73 && fallback.displayColor->height() == 57,
        "FXAA target allocation failure lost the resized tone mapping or Bloom output");
    const auto fallbackPixels = readColor(context, fallback.displayColor);
    const auto fallbackBytes = pool.estimatedInUseBytes;
    const auto cachedAfterFailure = pool.estimatedBytes;
    const size_t resizedPyramidBytes = (2u * (36*28 + 18*14 + 9*7 + 4*3) + 2*1) * 16;
    require(fallbackBytes == 73u * 57 * (16 + 8) && pool.peakEstimatedInUseBytes == fallbackBytes &&
        cachedAfterFailure == fallbackBytes + resizedPyramidBytes, "failed FXAA retained an intermediate or lost cached levels");
    context.failTexture.clear();
    const auto combined = renderer.renderFrame(input, camera, options);
    require(combined.color && combined.color->desc().debugName == "post/bloom:color0" &&
        combined.displayColor && combined.displayColor->width() == 73 && combined.displayColor->height() == 57 &&
        readColor(context, combined.displayColor) != fallbackPixels,
        "FXAA did not recover at the resized extent with Bloom enabled");
    const size_t recoveredBytes = fallbackBytes + 73u * 57u * 8u;
    const size_t recoveredAllocation = cachedAfterFailure + 73u * 57u * 8u;
    require(pool.estimatedInUseBytes == recoveredBytes && pool.peakEstimatedInUseBytes == recoveredBytes &&
        pool.estimatedBytes == recoveredAllocation, "FXAA recovery did not add exactly one target to the pool");
    options.display.antiAliasing = DisplayAntiAliasing::None;
    require(readColor(context, renderer.renderFrame(input, camera, options).displayColor) == fallbackPixels,
        "turning FXAA off did not restore the tone-mapped frame");
    require(pool.estimatedInUseBytes == fallbackBytes && pool.peakEstimatedInUseBytes == recoveredBytes &&
        pool.estimatedBytes == recoveredAllocation, "releasing FXAA lost the pool peak or cached allocation");
    renderer.resize(width, height);
}

static GLuint currentProgram() {
    GLint program = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    return static_cast<GLuint>(program);
}

static int uniform(const Shader& shader, const char* name) {
    const GLuint previous = currentProgram();
    shader.use();
    const GLuint program = currentProgram();
    GLint location = glGetUniformLocation(program, name), value = -1;
    require(location >= 0, "expected active uniform missing");
    glGetUniformiv(program, location, &value);
    if (previous != program) glUseProgram(previous);
    return value;
}

struct UniformSlot {
    GLint buffer = 0;
    GLint64 start = 0;
    GLint64 length = 0;

    static UniformSlot query(GLuint index) {
        UniformSlot slot;
        glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, index, &slot.buffer);
        glGetInteger64i_v(GL_UNIFORM_BUFFER_START, index, &slot.start);
        glGetInteger64i_v(GL_UNIFORM_BUFFER_SIZE, index, &slot.length);
        return slot;
    }
    bool operator==(const UniformSlot& other) const {
        return buffer == other.buffer && start == other.start && length == other.length;
    }
};

class UniformDrawProbe {
public:
    explicit UniformDrawProbe(GLuint slot) {
        slot_ = slot;
        result = {};
        nativeDraw_ = glad_glDrawArrays;
        glad_glDrawArrays = draw;
    }
    ~UniformDrawProbe() { glad_glDrawArrays = nativeDraw_; }
    static inline UniformSlot result;

private:
    static inline GLuint slot_ = 0;
    static inline PFNGLDRAWARRAYSPROC nativeDraw_ = nullptr;
    static void APIENTRY draw(GLenum mode, GLint first, GLsizei count) {
        result = UniformSlot::query(slot_);
        nativeDraw_(mode, first, count);
    }
};

static int boundBlockInt(RenderContext& context, const Geometry& geometry, const Shader& shader, const char* name) {
    const auto* layout = shader.programLayout();
    require(layout != nullptr, "expected a shader layout for a block member");
    for (const auto& block : layout->blocks) {
        const auto member = std::find_if(block.members.begin(), block.members.end(),
            [name](const auto& field) { return field.name == name; });
        if (member == block.members.end()) continue;
        const auto previousProgram = currentProgram();
        shader.use();
        // 绘制入口恢复宿主槽位，因此在原生绘制时记下实际区间。零顶点命令不会覆盖输出。
        const UniformDrawProbe probe(block.binding);
        context.draw(geometry, 0, 0);
        const auto [buffer, start, length] = UniformDrawProbe::result;
        GLint previousBuffer = 0;
        require(buffer != 0 && start >= 0 && length >= static_cast<GLint64>(member->offset + sizeof(int)),
            "block member is outside the bound uniform range");
        glGetIntegerv(GL_UNIFORM_BUFFER_BINDING, &previousBuffer);
        glBindBuffer(GL_UNIFORM_BUFFER, static_cast<GLuint>(buffer));
        int value = 0;
        glGetBufferSubData(GL_UNIFORM_BUFFER, static_cast<GLintptr>(start) + static_cast<GLintptr>(member->offset),
            sizeof(value), &value);
        glBindBuffer(GL_UNIFORM_BUFFER, static_cast<GLuint>(previousBuffer));
        glUseProgram(previousProgram);
        require(context.checkErrors("read bound block member"), "could not read the bound uniform range");
        return value;
    }
    throw std::runtime_error("expected block member missing");
}

static std::unique_ptr<Shader> compileTestShader(RenderContext& context, const char* label,
    const char* vertex, const char* fragment) {
    auto shader = context.createShader(label);
    require(shader && shader->compileAndReplace(vertex, fragment), "test program failed to compile");
    return shader;
}

static void verifyMeshPipelineBindings() {
    struct Recorder final : OpenGLRenderContext {
        std::vector<GraphicsPipeline> commands;
        void bindPipeline(GraphicsPipeline& pipeline) override { commands.push_back(pipeline); }
    } recorder;
    auto first = recorder.createShader("first");
    auto second = recorder.createShader("second");
    auto material = std::make_shared<Material>();
    RenderItem item;
    item.material = material;
    using Output = MeshPassPipeline::Output;
    MeshPassPipeline forward(Output::ForwardWithOutline);
    require(forward.bind(recorder, *first, item), "first mesh must bind the view");
    item.worldMatrix[3].x = 7.f;
    require(!forward.bind(recorder, *first, item) && recorder.commands.size() == 1,
        "translation alone caused redundant mesh state changes");
    // 即使关闭背面剔除，镜像仍会改变片元的正反面。混合、描边写入也不能从前一项继承。
    material->doubleSided = true;
    forward.bind(recorder, *first, item);
    item.worldMatrix[0].x = -1.f;
    forward.bind(recorder, *first, item);
    material->alphaMode = MaterialAlphaMode::Blend;
    forward.bind(recorder, *first, item);
    forward.bind(recorder, *first, item, true);
    require(recorder.commands.size() == 5 &&
        recorder.commands[1].rasterizationState.cullMode == CullMode::None &&
        recorder.commands[2].rasterizationState.frontFaceDir == FrontFaceDir::CW &&
        recorder.commands[3].rasterizationState.blendState.attachmentsBlendState.at(1).blendState.enabled &&
        !recorder.commands[3].rasterizationState.blendState.attachmentsBlendState.at(2).writeColor &&
        recorder.commands[4].rasterizationState.blendState.attachmentsBlendState.at(3).writeColor,
        "mesh pass reused incompatible raster state");
    require(forward.bind(recorder, *second, item, true) && recorder.commands.back().shader == second.get(),
        "program change must refresh view parameters");
    MeshPassPipeline next(Output::ForwardWithOutline);
    require(next.bind(recorder, *second, item, true) && recorder.commands.size() == 7,
        "mesh state was reused across passes");
}

class CountUniformQueries {
public:
    CountUniformQueries() {
        queries = 0;
        native_ = glad_glGetUniformLocation;
        glad_glGetUniformLocation = lookup;
    }
    ~CountUniformQueries() { glad_glGetUniformLocation = native_; }
    static inline unsigned queries = 0;

private:
    static inline PFNGLGETUNIFORMLOCATIONPROC native_ = nullptr;
    static GLint APIENTRY lookup(GLuint program, const char* name) {
        ++queries;
        return native_(program, name);
    }
};

static void verifyUniformBindingBoundary(RenderContext& context) {
    const char* vertex = R"glsl(#version 420 core
layout(location = 0) in vec2 position;
void main() { gl_Position = vec4(position, 0, 1); }
)glsl";
    const char* grouped = R"glsl(#version 420 core
layout(std140, binding = 0) uniform Draw { float amount; };
layout(std140, binding = 1) uniform View { float gain; };
layout(location = 0) out vec4 color;
void main() { color = vec4(amount * gain, 0, 0, 1); }
)glsl";
    const char* legacy = R"glsl(#version 420 core
layout(std140, binding = 0) uniform HostRange { float ranged; };
layout(std140, binding = 1) uniform HostWhole { float whole; };
layout(location = 0) out vec4 color;
void main() { color = vec4(ranged, whole, 0, 1); }
)glsl";
    auto engine = compileTestShader(context, "test grouped uniform boundary", vertex, grouped);
    auto host = compileTestShader(context, "test legacy uniform boundary", vertex, legacy);
    {
        // 同一个临时缓冲交替存放块成员和缺失参数名。缓存必须按内容命中，重链后 factor 会变成有效成员。
        CountUniformQueries counter;
        engine->use();
        std::string key;
        for (int i = 0; i < 4; ++i) {
            key = "amount";
            engine->setFloat(key.c_str(), .125f * i);
            key = "factor";
            engine->setFloat(key.c_str(), .25f);
        }
        require(counter.queries == 2, "repeated uniform block and absent names reached the driver");
    }
    GeometryDesc layout;
    layout.vertexCount = 3;
    layout.layout.strideBytes = 2 * sizeof(float);
    layout.layout.attributes = {{0, 2, 0}};
    const float vertices[] = {-1.f, -1.f, 3.f, -1.f, -1.f, 3.f};
    const auto triangle = context.createGeometry(layout, vertices);
    RenderTargetDesc desc;
    desc.debugName = "test uniform binding boundary";
    desc.width = desc.height = 1;
    desc.colors.emplace_back();
    RenderTarget target(context, desc);
    const DrawIndirectCommand command{3, 1, 0, 0};
    BufferDesc commands;
    commands.byteSize = sizeof(command);
    commands.usage = BufferUsage::Indirect;
    const auto indirect = context.createBuffer(commands, &command);
    require(indirect && context.transitionBuffer(*indirect, {0, sizeof(command)}, BufferAccess::Undefined,
        BufferAccess::IndirectRead), "could not prepare the indirect upload failure test");
    require(triangle && target.isValid() && context.beginRendering(target.framebuffer()),
        "could not begin the uniform binding boundary pass");

    GLint alignment = 0;
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &alignment);
    require(alignment > 0, "could not query host UBO alignment");
    struct HostBuffers {
        GLuint names[2]{};
        HostBuffers() { glGenBuffers(2, names); }
        ~HostBuffers() { glDeleteBuffers(2, names); }
    } buffers;
    const GLfloat atStart[4] = {.25f, 0, 0, 0};
    const GLfloat atOffset[4] = {.75f, 0, 0, 0};
    const GLintptr hostOffset = 16 * static_cast<GLintptr>(alignment);
    glBindBuffer(GL_UNIFORM_BUFFER, buffers.names[0]);
    glBufferData(GL_UNIFORM_BUFFER, hostOffset + sizeof(atOffset), nullptr, GL_STATIC_DRAW);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(atStart), atStart);
    glBufferSubData(GL_UNIFORM_BUFFER, hostOffset, sizeof(atOffset), atOffset);
    glBindBufferRange(GL_UNIFORM_BUFFER, 0, buffers.names[0], hostOffset, sizeof(atOffset));
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, buffers.names[0]);
    glBindBuffer(GL_UNIFORM_BUFFER, buffers.names[1]);
    const auto range = UniformSlot::query(0);
    const auto whole = UniformSlot::query(1);
    const auto hostStatePreserved = [&] {
        GLint generic = 0;
        glGetIntegerv(GL_UNIFORM_BUFFER_BINDING, &generic);
        return generic == static_cast<GLint>(buffers.names[1]) &&
            UniformSlot::query(0) == range && UniformSlot::query(1) == whole;
    };
    GraphicsPipeline pipeline;
    pipeline.rasterizationState.cullMode = CullMode::None;
    DepthStencilState depth;
    depth.depthTest = depth.depthWrite = false;
    context.setDepthStencilState(depth);
    pipeline.shader = engine.get();
    context.bindPipeline(pipeline);
    engine->setFloat("amount", .5f);
    engine->setFloat("gain", .25f);
    {
        UniformUploadProbe uploads;
        context.draw(*triangle, 0, 3);
        require(uploads.calls == 2 && context.checkErrors("grouped shader with host UBOs") && hostStatePreserved(),
            "first draw did not upload both blocks or changed the host uniform bindings");
        engine->setFloat("amount", .5f);
        context.draw(*triangle, 0, 3);
        require(uploads.calls == 2 && hostStatePreserved(), "unchanged uniforms were uploaded twice");
        engine->setFloat("amount", .75f);
        context.draw(*triangle, 0, 3);
        require(uploads.calls == 3 && hostStatePreserved(), "changing Draw uploaded View again");
        context.beginViewParameters();
        context.draw(*triangle, 0, 3);
        require(uploads.calls == 5 && hostStatePreserved(), "new storage reused ranges from the previous view");
    }
    // 连续网格提交期间复用索引槽，跨程序与嵌套退出后仍须恢复宿主的整缓冲和子范围绑定。
    const std::uint32_t indices[] = {0, 1, 2};
    layout.indexCount = 3;
    const auto indexed = context.createGeometry(layout, vertices, indices);
    require(bool(indexed), "could not create indexed mesh for binding test");
    GLuint hostArray = 0;
    glGenVertexArrays(1, &hostArray);
    glBindVertexArray(hostArray);
    {
        UniformUploadProbe uploads;
        RenderContext::MeshDrawScope batch(context);
        context.bindPipeline(pipeline);
        context.drawIndexed(*indexed, 0, 3);
        const auto draw = UniformSlot::query(0);
        const auto view = UniformSlot::query(1);
        require(!(draw == range) && !(view == whole), "mesh sequence released uniform ranges before the next draw");
        {
            RenderContext::MeshDrawScope nested(context);
            context.draw(*triangle, 0, 3);
        }
        require(uploads.calls == 0 && UniformSlot::query(0) == draw && UniformSlot::query(1) == view,
            "nested sequence changed unchanged uniform ranges");
        engine->setFloat("amount", .5f);
        context.draw(*triangle, 0, 3);
        require(uploads.calls == 1, "mesh sequence did not update just the changed block");
        host->use();
        context.draw(*triangle, 0, 3);
        require(hostStatePreserved(), "legacy shader saw mesh uniform slots inside a sequence");
        engine->use();
        engine->setFloat("amount", .75f);
        context.draw(*triangle, 0, 3);
    }
    require(hostStatePreserved() && context.checkErrors("mesh sequence"), "mesh sequence leaked uniform bindings");
    GLint restoredArray = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &restoredArray);
    require(hostArray && static_cast<GLuint>(restoredArray) == hostArray, "mesh sequence changed the host vertex array");
    glUseProgram(0);
    try {
        RenderContext::MeshDrawScope batch(context);
        context.bindPipeline(pipeline);
        context.drawIndexed(*indexed, 0, 3);
        GLint active = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &active);
        require(active != 0, "first draw of new sequence relied on stale program state");
        throw std::runtime_error("stop mesh sequence");
    } catch (const std::runtime_error& error) {
        require(std::string(error.what()) == "stop mesh sequence" && hostStatePreserved(),
            "interrupted mesh sequence leaked uniform bindings");
    }
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &restoredArray);
    glDeleteVertexArrays(1, &hostArray);
    require(static_cast<GLuint>(restoredArray) == hostArray, "interrupted sequence changed the host vertex array");
    // 变更 View 后强制上传失败，直接与间接绘制都必须重试该块。
    engine->setFloat("gain", .5f);
    {
        UniformUploadProbe reject(true);
        context.draw(*triangle, 0, 3);
        require(reject.calls != 0 && !context.checkErrors("expected uniform upload failure") && hostStatePreserved(),
            "a rejected grouped draw changed the host bindings or lost the error");
    }
    {
        UniformUploadProbe reject(true);
        require(!context.drawIndirect(*triangle, *indirect, 0) && reject.calls != 0 &&
            hostStatePreserved() && context.checkErrors("reported indirect upload failure"),
            "indirect draw did not return its upload failure or changed the host bindings");
    }
    pipeline.shader = host.get();
    context.bindPipeline(pipeline);
    context.draw(*triangle, 0, 3);
    context.endRendering();
    const auto pixel = readColor(context, target.colorTexture()).front();
    require(std::abs(pixel.r - .75f) < .001f && std::abs(pixel.g - .25f) < .001f &&
        context.checkErrors("legacy shader after grouped draws"),
        "legacy shader did not read the restored range and whole-buffer bindings");
    // 同名参数应写到两个独立块。矩阵数组的位置、名称和容量都必须来自本次成功链接。
    const char* updated = R"glsl(#version 420 core
layout(std140, binding = 0) uniform Draw { float factor; } drawData;
layout(std140, binding = 1) uniform View { float factor; mat4 palette[2]; } viewData;
uniform mat4 transforms[2];
layout(location = 0) out vec4 color;
void main() {
    color = vec4(drawData.factor, viewData.factor, transforms[1][0][0], viewData.palette[1][3][0]);
}
)glsl";
    require(engine->compileAndReplace(vertex, updated) && context.beginRendering(target.framebuffer()),
        "could not replace the grouped shader");
    pipeline.shader = engine.get();
    context.bindPipeline(pipeline);
    engine->setFloat("factor", .375f);
    const glm::mat4 matrices[]{glm::mat4(1.f), glm::mat4(.625f), glm::mat4(0.f)};
    require(!engine->setMat4Array("transforms[0]", matrices, 3) &&
        engine->setMat4Array("transforms[0]", matrices, 2), "wrong matrix array capacity after reload");
    // 数组前有标量，第二个矩阵为非对称值，能区分错位写入和行列互换。
    glm::mat4 palette[]{glm::mat4(1.f), glm::mat4(1.f), glm::mat4(0.f)};
    palette[1][3][0] = .8125f;
    require(!engine->setMat4Array("palette[0]", palette, 3) &&
        !engine->setMat4Array("palette[1]", palette, 2) &&
        engine->setMat4Array("palette[0]", palette, 2), "uniform block matrix range mismatch");
    context.draw(*triangle, 0, 3);
    context.endRendering();
    const auto replaced = readColor(context, target.colorTexture()).front();
    require(std::abs(replaced.r - .375f) < .001f && std::abs(replaced.g - .375f) < .001f &&
        std::abs(replaced.b - .625f) < .001f && std::abs(replaced.a - .8125f) < .001f &&
        hostStatePreserved() && context.checkErrors("reloaded parameter layout"),
        "reloaded uniform lookup lost a block member or matrix");
    require(engine->compileAndReplace(vertex, grouped), "could not restore the original shader");
    engine->use();
    require(!engine->setMat4Array("transforms[0]", matrices, 2), "stale matrix location after shader replacement");
    const char* standalone = R"glsl(#version 420 core
uniform float amount[2];
layout(location = 0) out vec4 color;
void main() { color = vec4(amount[0], amount[1], 0, 1); }
)glsl";
    engine->setFloat("amount", .125f);
    engine->setFloat("amount[1]", .25f);
    require(engine->compileAndReplace(vertex, standalone) && context.beginRendering(target.framebuffer()),
        "could not publish standalone parameters");
    context.bindPipeline(pipeline);
    {
        CountUniformQueries counter;
        engine->setFloat("amount", .75f);
        engine->setFloat("amount[1]", .375f);
        require(!engine->compileAndReplace(vertex, "#version 420 core\n#error rejected reload\n"),
            "intentionally invalid fragment unexpectedly linked");
        engine->setFloat("amount", .25f);
        engine->setFloat("amount[0]", .5f);
        require(counter.queries == 3, "failed reload invalidated cached standalone uniforms");
    }
    context.draw(*triangle, 0, 3);
    context.endRendering();
    const auto direct = readColor(context, target.colorTexture()).front();
    require(std::abs(direct.r - .5f) < .001f && std::abs(direct.g - .375f) < .001f,
        "relink retained the old parameter block or negative lookup");
    std::cout << "OpenGL restored host UBOs on success and rejection, legacy red/green 0.75 / 0.25\n";
}

static void checkRhiTextureUpload(FaultInjectingContext& context) {
    TextureDesc desc;
    desc.debugName = "RHI upload regression";
    desc.width = 2;
    desc.height = 2;
    // 两行像素数据各占 8 字节，行间有 3 个填充字节。
    const unsigned char source[] = {
        1, 2, 3, 4, 5, 6, 7, 8, 0, 0, 0,
        9, 10, 11, 12, 13, 14, 15, 16
    };
    TextureUpload2D upload;
    upload.pixels = source;
    upload.sizeBytes = sizeof(source) - 1;
    upload.rowPitchBytes = 11;
    require(!context.createTexture2D(desc, &upload), "truncated upload was accepted");
    upload.sizeBytes = sizeof(source);

    GLuint unpackBuffer = 0;
    glGenBuffers(1, &unpackBuffer);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, unpackBuffer);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 7);
    const auto uploaded = context.createTexture2D(desc, &upload);
    GLint restored = 0;
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &restored);
    require(restored == static_cast<GLint>(unpackBuffer), "upload lost host unpack buffer");
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &restored);
    require(restored == 7, "upload lost host unpack row length");
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &restored);
    require(restored == 8, "upload lost host unpack alignment");
    glDeleteBuffers(1, &unpackBuffer);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    require(uploaded != nullptr, "padded texture upload failed");
    context.bindTexture2D(0, uploaded.get());
    unsigned char readback[16] = {};
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, readback);
    for (unsigned int i = 0; i < sizeof(readback); ++i) {
        require(readback[i] == i + 1, "padded texture upload read the wrong bytes");
    }
    RenderTargetDesc targetDesc;
    targetDesc.debugName = "attachment transaction";
    targetDesc.width = 2;
    targetDesc.height = 2;
    targetDesc.colors.resize(2);
    targetDesc.colors[0].format = TextureFormat::RGBA8_SRGB;
    targetDesc.depth.enabled = true;
    RenderTarget target(context, targetDesc);
    const auto* oldColor = target.colorTexture();
    const auto* oldDepth = target.depthTexture();
    require(target.isValid() && context.beginRendering(target.framebuffer()), "initial framebuffer failed");
    context.endRendering();

    context.failTexture = "attachment transaction:color1";
    require(!target.resize(3, 4) && target.isValid() && target.width() == 2 && target.height() == 2 &&
        target.colorTexture() == oldColor && target.depthTexture() == oldDepth, "failed resize changed the old attachment set");
    context.failTexture.clear();
    require(context.beginRendering(target.framebuffer()), "failed resize lost the usable old framebuffer");
    context.endRendering();

    require(target.resize(3, 4) && target.colorTexture()->width() == 3 && target.depthTexture()->height() == 4,
        "attachment retry did not commit the new extent");
    context.bindTexture2D(0, target.colorTexture());
    GLint internalFormat = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &internalFormat);
    require(internalFormat == GL_SRGB8_ALPHA8, "resize lost sRGB storage");

    RenderTargetDesc invalidTarget;
    invalidTarget.debugName = "invalid partial attachment set";
    invalidTarget.colors.resize(2);
    invalidTarget.colors.back().format = TextureFormat::D24_UNorm;
    RenderTarget unsupported(context, invalidTarget);
    require(!unsupported.isValid() && unsupported.framebuffer().colorAttachments.empty(),
        "failed render target published a partial attachment set");
}

static void checkOpenGLFailureBoundaries(OpenGLRenderContext& context) {
    TextureDesc desc;
    desc.width = desc.height = 2;
    desc.debugName = "pre-existing error isolation regression";
    desc.usage = TextureUsage::Sampled | TextureUsage::ColorAttachment;
    require(glGetError() == GL_NO_ERROR, "unexpected error before the GL failure test");
    // 在核心模式上下文中，GL_TEXTURE_2D 不能用作 glEnable 的参数。
    glEnable(GL_TEXTURE_2D);
    auto color = context.createTexture2D(desc);
    require(color && glGetError() == GL_NO_ERROR, "an earlier GL error rejected a valid upload");

    FrameBufferInfo active;
    ColorAttachment attachment;
    attachment.texture = color.get();
    attachment.clearColor = glm::vec4(0.25f, 0.5f, 0.75f, 1);
    active.colorAttachments.push_back(attachment);
    require(context.beginRendering(active), "baseline color framebuffer failed");
    GLint beforeDraw = 0, beforeRead = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &beforeDraw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &beforeRead);

    desc.format = TextureFormat::D24_UNorm;
    desc.usage = TextureUsage::DepthStencilAttachment;
    auto depth = context.createTexture2D(desc);
    require(depth != nullptr, "depth texture preparation failed");
    FrameBufferInfo incompatible;
    incompatible.depthStencilAttachment.texture = depth.get();
    incompatible.depthStencilAttachment.useStencil = true;
    require(!context.beginRendering(incompatible), "incomplete framebuffer was accepted");
    GLint draw = 0, read = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    require(draw == beforeDraw && read == beforeRead, "failed framebuffer changed the active draw/read bindings");
    glm::vec4 pixel;
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, &pixel.x);
    require(glm::length(pixel - attachment.clearColor) < 0.01f, "failed framebuffer cleared the existing color");
    incompatible.depthStencilAttachment.useStencil = false;
    require(context.beginRendering(incompatible), "corrected framebuffer did not retry preparation");
    context.endRendering();
    context.endRendering(); // 结束外层的基准渲染阶段。
    require(glGetError() == GL_NO_ERROR, "unexpected error after framebuffer retry");
}

class ManualModelExecutor final : public ModelExecutor {
public:
    bool reject = false;
    std::function<void()> onSubmit;
    std::vector<std::function<void()>> tasks;
    bool submit(JobGroup group) override {
        if (onSubmit) std::exchange(onSubmit, {})();
        if (reject) return false;
        tasks.push_back([group = std::move(group)]() mutable {
            JobSystem manual({1, 0, 0});
            require(manual.submit(std::move(group)), "invalid import graph");
            while (manual.runOne(JobLane::IO) || manual.runOne(JobLane::CPU)) {}
        });
        return true;
    }
    void finish(std::size_t index) { std::exchange(tasks.at(index), {})(); }
    void shutdown() override { tasks.clear(); }
};

static void checkHierarchy(AssetManager& assets, const std::filesystem::path& folder) {
    using Keep = ProjectDocument::Keep;
    Scene scene("Hierarchy");
    const auto add = [&](const char* name, SceneNode* parent = nullptr) {
        auto node = std::make_unique<SceneNode>(name);
        auto* result = node.get();
        require(scene.attach(std::move(node), parent), "cannot attach hierarchy fixture");
        return result;
    };
    auto* spare = add("Spare");
    auto* left = add("Left");
    auto* right = add("Right");
    auto* a = add("A", left);
    auto* b = add("B", left);
    add("C", right);
    const auto source = glm::translate(glm::mat4(1), glm::vec3(3, 0, 0));
    a->getTransform().SetSourceLocalMatrix(source);
    a->getTransform().setLocalPosition({2, 0, 0});
    left->getTransform().setLocalPosition({10, 0, 0});
    right->getTransform().setLocalPosition({-4, 0, 0});
    ProjectDocument document(scene, assets, "tree");
    auto& history = document.history();
    const auto old = scene.hierarchy();
    const auto id = a->getId(), target = right->getId();
    const auto x = [&] {
        scene.updateWorldTransforms();
        return a->getTransform().worldMatrix()[3].x;
    };
    // 左侧 10 + 2 + 3 = 15，换到右侧为 -4 + 16 + 3。只保留局部值则为 -4 + 2 + 3。
    const auto path = folder / "hierarchy.renderproj";
    require(x() == 15 && document.reparent({id, b->getId()}, target, Keep::World) && x() == 15 &&
        a->getTransform().localPosition().x == 16 && a->getTransform().GetSourceLocalMatrix() == source &&
        right->getChildren().size() == 3 && right->getChildren().at(1).get() == a &&
        document.save(path) && history.undo(scene) && scene.hierarchy() == old && x() == 15 &&
        history.redo(scene) && history.atSavePoint() && !document.hasUnsavedChanges(), "world reparent or undo failed");
    const auto saved = scene.hierarchy();
    require(!document.reparent({target}, id, Keep::Local) && !document.reparent({id, 0}, target, Keep::World) &&
        !document.reparent({id}, id, Keep::Local) && !document.reparent({id}, ~target, Keep::World) &&
        history.atSavePoint() && scene.hierarchy() == saved, "bad target moved the group");
    require(history.undo(scene) && document.reparent({id}, target, Keep::Local) && x() == 1 &&
        a->getTransform().localPosition().x == 2 && !history.canRedo() && document.open(path) &&
        scene.hierarchy() == saved && x() == 15 && !history.canUndo(), "local reparent or hierarchy reload failed");

    // 新父旋转 45 度，旧父缩放 X 两倍。组内第一项可表示，第二项含剪切，必须整组拒绝。
    right->getTransform().setLocalScale({2, 1, 1});
    left->getTransform().setLocalRotation({0, 0, 45});
    const auto before = NodeTransform(*b);
    const auto untouched = NodeTransform(*spare);
    require(!document.reparent({spare->getId(), b->getId()}, left->getId(), Keep::World) &&
        NodeTransform(*b) == before && NodeTransform(*spare) == untouched && scene.hierarchy() == saved && history.atSavePoint() && !history.canUndo(),
        "sheared basis accepted");
    left->getTransform().setLocalScale({0, 1, 1});
    require(!document.reparent({id}, left->getId(), Keep::World) && scene.hierarchy() == saved &&
        history.atSavePoint(), "singular parent accepted");
    left->getTransform().setLocalRotation({0, 0, 0});
    left->getTransform().setLocalScale({-1, 1, 1});
    const auto world = x();
    require(document.reparent({id}, left->getId(), Keep::World) && x() == world &&
        a->getTransform().localScale().x == -2 && history.undo(scene), "reflection lost");
    // 来源矩阵可以不可逆，保持世界只要求父矩阵可逆。
    b->getTransform().SetSourceLocalMatrix(glm::scale(glm::mat4(1), glm::vec3(0, 1, 1)));
    require(keepWorldTransform(*b, glm::mat4(1)).has_value(), "inverted source matrix during reparent");
    auto broken = saved;
    broken.front().parent = broken.front().node;
    require(!scene.setHierarchy(broken) && scene.hierarchy() == saved, "cycle accepted");
    broken.front() = broken.back();
    require(!scene.setHierarchy(broken) && scene.hierarchy() == saved, "duplicate identity accepted");
    std::cout << "Hierarchy: world=15 edit=16 local=1, mirror, sibling order, undo, cycle/shear/singular rejected\n";
}

namespace project_document_tests {
namespace fs = std::filesystem;

// 每套用例使用独立的工作目录。同一文档中的保存、迁移和重开共享文件，重新构建场景及资产管理器。
class ProjectCases {
public:
    explicit ProjectCases(FaultInjectingContext& device) : context(device) {}

    void run() {
        fs::create_directories(moved);
        verifySceneSections();
        verifyLightingHistory();
        verifyEmitterAppearance();
        verifyFixedProject();
        verifyPresetSlots();
        verifyRelocation();
    }

private:
    FaultInjectingContext& context;
    const fs::path folder = fs::path("logs/material-regression") / newPersistentId();
    const fs::path moved = folder / "moved";

    static std::string read(const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }

    void verifySceneSections() {
        AssetManager assets(context, ".");
        checkHierarchy(assets, folder);
        verifyEffects(assets);
        verifyViewpoints(assets);
        verifyInterleavedImports(assets);
        verifyGroups(assets);
        verifyLocalTransforms(assets);
    }

    void verifyEffects(AssetManager& assets) {
        Scene scene("Effects");
        RenderFrameOptions options;
        ProjectDocument doc(scene, assets, "effects");
        auto& effects = doc.effects();
        auto& history = doc.history();
        effects.bind(options);
        LightingState fog;
        fog.fog.emplace();
        const auto id = doc.lighting().add(fog);
        require(id && options.froxelFog.enabled && options.froxelFog.localLighting.enabled &&
            options.analyticFog.extinction == 0 && history.undo(scene) && !scene.findNode(id) &&
            !options.froxelFog.enabled && options.analyticFog.extinction == AnalyticFogOptions{}.extinction &&
            !doc.hasUnsavedChanges(), "fog switch was not part of add command");
        auto draft = options;
        draft.display.exposure = 2.f;
        require(effects.edit(draft, true) && options.display.exposure == 2.f && history.canRedo() &&
            !doc.save(folder / "effects.renderproj") && effects.finish(false) && !doc.hasUnsavedChanges() &&
            options.display.exposure == DisplayOptions{}.exposure && history.redo(scene) &&
            scene.findNode(id) && options.froxelFog.enabled, "effect preview ate redo or lost the fog");
        draft = options;
        draft.clearColor = {.25f, .5f, .1f, 1.f};
        draft.froxelFog.enabled = false;
        draft.froxelFog.tileSize = 12;
        draft.froxelFog.localLighting.depthSamples = 6;
        draft.display.exposure = 1.75f;
        draft.display.grade.enabled = true;
        draft.display.grade.highlights = {.1f, .2f, .3f};
        draft.display.autoExposure.enabled = true;
        draft.display.toneCurve = ToneCurve::Filmic;
        draft.display.lens.enabled = true;
        draft.display.lens.zoom = 1.25f;
        draft.depthOfField.enabled = true;
        draft.screenSpaceAo.algorithm = ScreenSpaceAoAlgorithm::Gtao;
        draft.screenSpaceReflection.enabled = true;
        draft.effect = PostProcessEffect::RadialBlur;
        draft.radialBlur.pixelFilter.samples = RadialSampleCount::Sixteen;
        draft.bloom.enabled = false;
        draft.pixelRipple.radiusPx = 127.f;
        draft.shutterBlur.samples = 11;
        VolumeProfile zone;
        zone.name = "同名区域";
        zone.global = false;
        zone.center = {3, 2, 1};
        zone.tone.mode = VolumeOverride::Bypass;
        draft.volumeProfiles.push_back(zone);
        zone.tone.mode = VolumeOverride::Blend;
        zone.weight = .4f;
        draft.volumeProfiles.push_back(zone);
        require(effects.edit(draft, true), "effects draft was not displayed");
        draft.display.exposure = 2.25f;
        const auto file = folder / "effects.renderproj";
        require(effects.edit(draft, true) && effects.finish(true) && doc.save(file) && history.undo(scene) &&
            options.volumeProfiles.empty() && options.froxelFog.enabled && history.redo(scene) &&
            !doc.hasUnsavedChanges() && options.display.exposure == 2.25f, "effect drag was not atomic");
        const auto bytes = read(file);
        draft.volumeProfiles.front().weight = 1.1f;
        require(!effects.edit(draft) && !doc.hasUnsavedChanges(), "bad volume accepted");
        const auto reject = [&](std::string field, std::string value) {
            auto bad = bytes;
            const auto start = bad.find(field, bad.find("effects 2 "));
            require(start != std::string::npos, "missing effect field");
            bad.replace(start, field.size(), value);
            std::ofstream(folder / "bad-effect.renderproj", std::ios::binary) << bad;
            require(!doc.open(folder / "bad-effect.renderproj") && history.canUndo() && history.atSavePoint() &&
                options.volumeProfiles.size() == 2 && read(file) == bytes, "bad effect overwrote the live project");
        };
        reject("effects 2 ", "effects 1 ");
        reject("grid 12", "grid 0");
        reject("post 1", "post 77");
        reject("post 1 0", "post 1 -1");
        reject("profiles ", "profiles 99999999");
        reject("tone 0", "tone 42");
        reject("exposure 0 2.25", "exposure 0 nan");
        Scene fresh("Effects");
        RenderFrameOptions live;
        live.renderScale = .67f;
        live.froxelFog.enabled = true;
        live.froxelFog.measureGpu = true;
        live.depthOfField.exportCircleOfConfusion = true;
        live.time = 73.f;
        live.pixelRipple.startTimeSeconds = 29.f;
        ProjectDocument reopened(fresh, assets, "effects");
        require(reopened.open(file), "effect project did not reopen");
        reopened.effects().bind(live);
        require(live.clearColor == draft.clearColor && !live.froxelFog.enabled && live.froxelFog.tileSize == 12 &&
            live.froxelFog.localLighting.depthSamples == 6 && live.display.exposure == 2.25f &&
            live.display.lens.zoom == 1.25f && live.display.grade.highlights == draft.display.grade.highlights &&
            live.effect == draft.effect && live.shutterBlur.samples == 11 && live.bloom.enabled == false &&
            live.volumeProfiles.size() == 2 && live.volumeProfiles[0].name == zone.name &&
            live.volumeProfiles[0].tone.mode == VolumeOverride::Bypass && live.volumeProfiles[1].weight == .4f &&
            live.renderScale == .67f && live.froxelFog.measureGpu && live.depthOfField.exportCircleOfConfusion &&
            live.time == 73.f && live.pixelRipple.startTimeSeconds == 29.f && reopened.save(file) && read(file) == bytes,
            "effects or host settings did not survive project load");
        // 场景风格独立于材质，可撤销，坏文件不能污染当前视图。
        require(live.sceneStyle.mode == SceneStyle::Material, "default scene style changed on load");
        auto styled = options;
        styled.sceneStyle = {SceneStyle::Illustrated, .8f, .04f, {.45f, .6f, .92f}};
        const auto styleFile = folder / "styled.renderproj";
        require(effects.edit(styled) && options.sceneStyle.mode == SceneStyle::Illustrated &&
            history.undo(scene) && options.sceneStyle.mode == SceneStyle::Material &&
            history.redo(scene) && doc.save(styleFile), "style edit lost undo or redo");
        auto styleText = read(styleFile);
        const auto startStyle = styleText.find("style 1 ");
        require(startStyle != std::string::npos && reopened.open(styleFile) &&
            live.sceneStyle.mode == SceneStyle::Illustrated && live.sceneStyle.strength == .8f &&
            live.sceneStyle.softness == .04f && live.sceneStyle.shadowTint == styled.sceneStyle.shadowTint &&
            reopened.save(styleFile) && read(styleFile) == styleText, "lighting style did not round trip");
        styleText.replace(startStyle, 8, "style 2 ");
        std::ofstream(folder / "bad-style.renderproj", std::ios::binary) << styleText;
        require(!reopened.open(folder / "bad-style.renderproj") && live.sceneStyle.mode == SceneStyle::Illustrated &&
            reopened.open(file) && live.sceneStyle.mode == SceneStyle::Material, "invalid or stale style leaked");
        std::cout << "Effects: 2 ordered volumes, fog off, host diagnostics retained, exact round trip\n";
    }

    void verifyViewpoints(AssetManager& assets) {
        Scene scene("Viewpoints");
        Camera camera({1, 2, 3});
        ProjectDocument doc(scene, assets, "views");
        auto& views = doc.cameras();
        views.bind(camera);
        const auto initial = views.active();
        const auto identity = camera.getView(1.f).cameraId;
        const auto path = folder / "views.renderproj";
        auto& history = doc.history();
        camera.setPosition({4, 5, 6});
        camera.setOrientation(27, -22);
        camera.setVerticalFov(62);
        require(!doc.hasUnsavedChanges() && views.add() && views.active() != initial && doc.hasUnsavedChanges(),
            "camera capture did not edit the document");
        const auto other = views.active();
        camera.setPosition({7, 8, 9});
        require(views.update() && views.select(initial) && camera.position() == glm::vec3(1, 2, 3) &&
            history.undo(scene) && views.active() == other && camera.position() == glm::vec3(7, 8, 9) &&
            camera.getView(1.f).cameraId == identity && history.redo(scene) && doc.save(path),
            "camera switching or history lost the pose or runtime identity");
        require(views.select(other) && history.undo(scene) && !views.select("stale") && history.canRedo() &&
            !doc.hasUnsavedChanges(), "stale camera edit consumed redo");
        // 当前自由取景可不同于保存的机位，手动保存项目时两者都要保留。
        camera.setPosition({11, 12, 13});
        require(doc.save(path) && history.canRedo(), "free view did not save");
        const auto bytes = read(path);
        const auto corrupt = [&](std::string key, std::string value) {
            auto bad = bytes;
            const auto start = bad.find(key, bad.find("cameras 1 "));
            require(start != std::string::npos, "missing camera field");
            bad.replace(start, key.size(), value);
            std::ofstream(folder / "bad-camera.renderproj", std::ios::binary) << bad;
            require(!doc.open(folder / "bad-camera.renderproj") && history.canRedo() && history.atSavePoint() &&
                camera.position() == glm::vec3(11, 12, 13) && views.active() == initial && read(path) == bytes,
                "damaged camera replaced live data");
        };
        corrupt(initial, newPersistentId());
        corrupt(other, initial);
        corrupt(" 11 12 13 ", " nan 12 13 ");
        corrupt(" 27 -22 62", " 27 -22 180");
        Scene fresh("Views");
        Camera second;
        ProjectDocument restored(fresh, assets, "views");
        require(restored.open(path), "camera project did not open");
        restored.cameras().bind(second);
        require(restored.cameras().active() == initial && second.position() == camera.position() &&
            !restored.hasUnsavedChanges() && restored.cameras().select(other) &&
            second.position() == glm::vec3(7, 8, 9) && second.yaw() == 27 && second.pitch() == -22 &&
            second.verticalFov() == 62 && restored.history().undo(fresh) && !restored.hasUnsavedChanges() &&
            restored.save(path) && read(path) == bytes, "active, live or named view lost on reopen");
        std::cout << "Cameras: active and live distinct, switch, undo, redo, FOV and duplicate ID guards passed\n";
    }

    void verifyInterleavedImports(AssetManager& assets) {
        Scene ordered("Interleaved imports");
        auto a = std::make_unique<SceneNode>("A"), b = std::make_unique<SceneNode>("B");
        auto lamp = std::make_unique<SceneNode>("L");
        lamp->setLight(SceneLight{});
        const auto parent = a->getId(), child = b->getId(), light = lamp->getId();
        require(ordered.attach(std::move(a)) && ordered.attach(std::move(b)) && ordered.attach(std::move(lamp)),
            "cannot create interleaved roots");
        ProjectDocument doc(ordered, assets, "ordering");
        auto& history = doc.history();
        const auto model = assets.loadModelAsset("tests/fixtures/uv_sampler.gltf");
        const auto file = folder / "order.renderproj";
        require(model && doc.reparent({child}, parent, ProjectDocument::Keep::Local) &&
            doc.lighting().remove(light) && doc.attachModel(*model) && history.undo(ordered) && doc.save(file),
            "cannot prepare late import");
        const auto saved = ordered.hierarchy();
        const auto bytes = read(file);
        require(history.undo(ordered) && history.redo(ordered) && history.atSavePoint() &&
            ordered.hierarchy() == saved && doc.save(file) && read(file) == bytes &&
            history.redo(ordered) && !ordered.findNode(light), "late import moved past the saved light");
        require(history.undo(ordered) && ordered.getRootChildren().at(1)->getId() == light,
            "restored tail crossed the new root");
        // 末尾模型撤销期间又收到一个异步根。重做必须回到原位置，并允许下一条结构命令继续重做。
        auto drag = AssetDrag::capture(ordered, *ordered.getMeshNodes().front()->getMeshes().front(), AssetKind::Model, nullptr);
        require(bool(drag), "cannot capture model for replay");
        const auto dropped = doc.dropAsset(*drag, nullptr).root;
        require(dropped && doc.reparent({child}, dropped, ProjectDocument::Keep::Local) &&
            history.undo(ordered) && history.undo(ordered) && doc.attachModel(*model) && history.redo(ordered) &&
            ordered.getRootChildren().at(3)->getId() == dropped && history.redo(ordered) &&
            ordered.findNode(child)->getParent() == ordered.findNode(dropped), "late import reordered redone model");
        std::cout << "Late roots: lamp and model retain insertion position, save is byte-identical, redo chain valid\n";
    }

    void verifyGroups(AssetManager& assets) {
        Scene objects("Groups");
        ProjectDocument doc(objects, assets, "groups");
        auto& history = doc.history();
        const auto file = folder / "groups.renderproj";
        const auto group = doc.createGroup("Pair A");
        auto model = assets.loadModelAsset("tests/fixtures/uv_sampler.gltf");
        require(group && model && !doc.createGroup("") && !doc.createGroup("bad\nname"),
            "group creation or validation failed");
        const auto first = doc.addModel(*model);
        require(first && history.undo(objects) && !objects.findNode(first) &&
            history.redo(objects) && objects.findNode(first) &&
            doc.reparent({first}, group, ProjectDocument::Keep::Local), "model creation missing from history");
        auto& original = *objects.getMeshNodes().front()->getMeshes().front();
        const auto target = MaterialTarget::capture(objects, original, MaterialScope::Instance).value();
        require(editMaterial(history, objects, target, {{"roughness", .25f}}), "copy material setup failed");
        const auto copy = doc.duplicateObject(group);
        require(copy && copy != group && objects.getMeshNodes().size() == 2, "copy of group failed");
        auto* root = objects.findNode(copy);
        const auto second = root->getChildren().front()->getId();
        auto& local = *objects.getMeshNodes().back()->getMeshes().front();
        require(second != first && original.geometryAsset() == local.geometryAsset() &&
            original.effectiveMaterialAsset() == local.effectiveMaterialAsset() &&
            original.materialInstance != local.materialInstance && local.resolvedMaterial().roughness == .25f &&
            editMaterial(history, objects, MaterialTarget::capture(objects, local, MaterialScope::Instance).value(),
                {{"roughness", .75f}}) && original.resolvedMaterial().roughness == .25f && doc.save(file),
            "group copy shared an instance override or failed to save");
        const auto saved = read(file);
        const auto order = objects.hierarchy();
        const auto drag = AssetDrag::capture(objects, local, AssetKind::Model, nullptr).value();
        require(doc.removeObject(copy) && !objects.findNode(second) && !doc.removeObject(copy) &&
            history.undo(objects) && objects.findNode(copy) == root && objects.hierarchy() == order &&
            doc.dropAsset(drag, nullptr).result == AssetDropResult::Expired && !doc.hasUnsavedChanges() &&
            doc.save(file) && read(file) == saved && history.canRedo(), "deletion lost identity, ordering or save point");
        AssetManager fresh(context, ".");
        Scene reopened("Groups");
        ProjectDocument other(reopened, fresh, "groups");
        require(other.open(file) && reopened.getRootChildren().size() == 2 && reopened.getMeshNodes().size() == 2 &&
            reopened.getMeshNodes().front()->getMeshes().front()->resolvedMaterial().roughness == .25f &&
            reopened.getMeshNodes().back()->getMeshes().front()->resolvedMaterial().roughness == .75f &&
            other.save(file) && read(file) == saved, "cold group reload changed identity or edits");
        require(history.redo(objects) && !objects.findNode(second) && doc.save(file) && !doc.hasUnsavedChanges(),
            "group removal not saved");
        Scene trimmed("Groups");
        ProjectDocument deleted(trimmed, fresh, "groups");
        require(deleted.open(file) && trimmed.getRootChildren().size() == 1 &&
            trimmed.getMeshNodes().size() == 1 && !deleted.history().canUndo(), "deleted group came back");
        require(history.undo(objects) && doc.removeObject(first) && history.undo(objects) &&
            objects.hierarchy() == order && !doc.duplicateObject(0) && !doc.removeObject(0),
            "nested deletion or stale command changed order");
        std::cout << "Groups: stable IDs after undo, shared source, independent overrides, cold deletion persisted\n";
    }

    void verifyLocalTransforms(AssetManager& assets) {
        // 导入矩阵在编辑层右侧。直接保存采样后的局部矩阵会重复平移或丢掉镜像。
        Scene scene("Local transforms");
        ProjectDocument project(scene, assets, "ordinary");
        const auto model = assets.loadModelAsset("tests/fixtures/uv_sampler.gltf");
        require(model && project.attachModel(*model) && project.attachModel(*model), "cannot prepare model pair");
        const auto file = folder / "pair.renderproj";
        auto* first = scene.getMeshNodes().front();
        auto* second = scene.getMeshNodes().back();
        const auto sourceMatrix = first->getTransform().GetSourceLocalMatrix();
        NodeTransform expected(*first);
        expected.position = {2.f, -3.f, 4.f};
        expected.rotation = {11.f, 22.f, 33.f};
        expected.scale = {-2.f, 3.f, .5f};
        auto& edits = project.transforms();
        auto& history = project.history();
        const SelectionItem target{first->getId()};
        require(edits.begin({target}) && edits.previewLocal(target, expected) && edits.finish(true) &&
            edits.setVisible(*second, false) && project.save(file) && !project.hasUnsavedChanges(),
            "ordinary TRS and visibility did not save");
        const auto bytes = read(file);
        require(history.undo(scene) && second->isVisibleSelf() && project.hasUnsavedChanges() &&
            history.redo(scene) && !project.hasUnsavedChanges(), "ordinary save point lost");
        Scene restored("Pair");
        AssetManager fresh(context, ".");
        ProjectDocument opened(restored, fresh, "ordinary");
        require(opened.open(file) && restored.getRootChildren().size() == 2 && !opened.hasUnsavedChanges(),
            "ordinary saved pair did not reopen");
        auto* a = restored.getMeshNodes().front();
        auto* b = restored.getMeshNodes().back();
        require(a->getTransform().GetSourceLocalMatrix() == sourceMatrix && NodeTransform(*a) == expected &&
            !b->isVisibleSelf() && b->getTransform().localPosition() == glm::vec3(0) &&
            a->getMeshes().front()->source == b->getMeshes().front()->source,
            "model slots, source matrix or independent edits lost");
        require(history.undo(scene), "cannot stage failed read");
        const auto reject = [&](const std::string& bad) {
            const auto invalid = folder / "invalid-nodes.renderproj";
            std::ofstream(invalid, std::ios::binary) << bad;
            require(!project.open(invalid) && second->isVisibleSelf() && NodeTransform(*first) == expected &&
                history.canRedo() && project.hasUnsavedChanges() && read(file) == bytes,
                "invalid node data polluted the live project");
        };
        const auto field = bytes.find(" 2 -3 4 11 22 33 -2 3 0.5");
        require(field != std::string::npos, "missing editable TRS fields");
        reject(std::string(bytes).replace(field, 2, " nan"));
        reject(std::string(bytes).replace(field, 2, " inf"));
        reject(bytes.substr(0, field));
        const auto key = bytes.find("node \"");
        require(key != std::string::npos, "missing node binding");
        reject(std::string(bytes).replace(key + 6, 1, "!"));
        const auto next = bytes.find("node \"", key + 6);
        require(next != std::string::npos, "pair missing second key");
        reject(std::string(bytes).replace(next + 6, 41, bytes.substr(key + 6, 41)));
        const auto source = bytes.find(" 1 0 0 0 ", field);
        require(source != std::string::npos, "source matrix missing");
        reject(std::string(bytes).replace(source, 2, " 2"));
        // 非法来源节点必须在发布前拒绝，不能让登记异常逃到宿主主循环。
        auto invalid = std::make_shared<ModelAsset>(*model);
        invalid->root = std::make_shared<ModelNodeAsset>(*model->root);
        auto child = std::make_shared<ModelNodeAsset>();
        invalid->root->children.push_back(child);
        for (const auto& name : {std::string("A\nB"), std::string(65536, 'x')}) {
            child->name = name;
            require(!project.attachModel(*invalid) && scene.getRootChildren().size() == 2 &&
                history.canRedo() && project.hasUnsavedChanges() && read(file) == bytes,
                "malformed model registration changed live state");
        }
        require(history.redo(scene) && !project.hasUnsavedChanges(), "failed read consumed redo");
        require(!project.attachModel(*invalid) && history.atSavePoint() && !project.hasUnsavedChanges() &&
            edits.setVisible(*second, true) && history.undo(scene) && history.atSavePoint(),
            "rejected registration lost save point or prevented editing");
        // 模型根之间建立父子关系，来源仍各有一份独立的槽寻址表。
        const auto nested = moved / "nested.renderproj";
        const auto parent = scene.getRootChildren().front()->getId();
        const auto childId = scene.getRootChildren().back()->getId();
        require(project.reparent({childId}, parent, ProjectDocument::Keep::Local) && project.save(nested),
            "nested model save failed");
        Scene tree("Nested pair");
        ProjectDocument nestedProject(tree, fresh, "ordinary");
        require(nestedProject.open(nested) && tree.getRootChildren().size() == 1 && tree.getMeshNodes().size() == 2 &&
            NodeTransform(*tree.getMeshNodes().front()) == expected && !tree.getMeshNodes().back()->isVisibleSelf() &&
            tree.getMeshNodes().front()->getMeshes().front()->source == tree.getMeshNodes().back()->getMeshes().front()->source,
            "nested models lost shared geometry or edits");
        auto badTree = read(nested);
        const auto rootKey = badTree.find("link \"");
        const auto rootParent = badTree.find("\"root\"", rootKey);
        require(rootKey != std::string::npos && rootParent != std::string::npos, "missing hierarchy");
        badTree.replace(rootParent, 6, badTree.substr(rootKey + 5, rootParent - rootKey - 6));
        const auto corrupt = moved / "cycle.renderproj";
        std::ofstream(corrupt, std::ios::binary) << badTree;
        require(!project.open(corrupt) && history.atSavePoint() && history.canUndo() &&
            scene.findNode(childId)->getParent() == scene.findNode(parent), "corrupt hierarchy damaged live state");
        std::cout << "Ordinary scene: mirrored TRS, hidden sibling, shared source, cold open, corrupt rollback "
            "and malformed model names rejected before attach\n";
    }

    void verifyLightingHistory() {
        AssetManager assets(context, ".");
        const auto preset = [](Scene& scene) {
            auto& lamp = scene.addSpotLight({1, 2, 3}, {0, -1, 0}, glm::vec3(1.f), 7.f);
            lamp.getLight()->innerAngle = 12.f;
            lamp.getLight()->outerAngle = 31.f;
            return &lamp;
        };
        Scene scene("lighting");
        auto* lamp = preset(scene);
        const auto id = lamp->getId();
        ProjectDocument document(scene, assets, "lighting");
        auto& objects = document.lighting();
        auto& history = document.history();
        const auto initial = LightingState::capture(*lamp);
        auto edited = initial;
        edited.position = {.25f, 6.f, 3.f};
        edited.light->direction = {1, 0, -1};
        edited.light->intensity = 25.f;
        edited.light->attenuationModel = LocalLightAttenuationModel::InverseSquare;
        edited.light->innerAngle = 7.f;
        require(objects.edit(id, initial, edited) && document.hasUnsavedChanges() &&
            !objects.edit(id, initial, edited), "missing light edit or stale edit target accepted");
        auto drag = edited;
        drag.light->intensity += 1.f;
        require(history.undo(scene) && objects.preview(id, drag) && history.canRedo() &&
            document.hasUnsavedChanges() && !document.save(folder / "preview.renderproj") &&
            objects.finishPreview(false) && history.canRedo() && !document.hasUnsavedChanges() &&
            LightingState::capture(*lamp) == initial, "escape lost lighting state, save point or redo");
        require(objects.preview(id, drag) && objects.preview(id, edited) && objects.finishPreview(true) &&
            history.undo(scene) && LightingState::capture(*lamp) == initial && history.redo(scene),
            "multi-frame lighting drag did not become a single command");
        auto invalid = edited;
        invalid.light->innerAngle = 70.f;
        require(!objects.edit(id, edited, invalid) && history.undo(scene) && !document.hasUnsavedChanges() &&
            LightingState::capture(*lamp) == initial && history.redo(scene), "invalid cone corrupted history");

        LightingState mist;
        mist.rotation = {5.f, 10.f, 15.f};
        mist.scale = {-1.f, 2.f, .05f};
        mist.fog = FogMedium{FogMediumShape::Sphere, .86f, {.8f, .7f, .66f}, .5f, 3.5f,
            FogDensityProfile{.2f, {.11f, -.2f, .25f}, .15f}};
        const auto fog = objects.add(mist);
        auto duplicate = edited;
        duplicate.light->enabled = false;
        const auto copy = objects.add(duplicate);
        require(fog && copy && objects.remove(id) && !scene.findNode(id) && history.undo(scene) &&
            scene.findNode(id) == lamp && history.redo(scene) && !scene.findNode(id) && scene.findNode(copy),
            "removing a preset light changed another node or lost identity");
        require(history.undo(scene) && scene.getRootChildren().front().get() == lamp &&
            extractRenderFrameInput(scene).spotLights.front()->getIntensity() == 25.f && history.redo(scene),
            "undo changed the lighting priority");
        const auto file = folder / "lighting.renderproj";
        require(document.save(file) && !document.hasUnsavedChanges(), "could not save lighting project");
        // 删除预设灯后，其下一项被外部拆走或改挂。撤销应可重试，不能插回半个节点或越过保存点。
        auto missing = scene.detach(scene.findNode(fog));
        const auto rejectedUndo = [&] {
            return !history.undo(scene) && history.atSavePoint() && history.canUndo() && !history.canRedo() &&
                !document.hasUnsavedChanges() && !scene.findNode(id);
        };
        require(missing && rejectedUndo(), "undo with missing sibling changed the scene or history");
        auto parent = std::make_unique<SceneNode>("replacement parent");
        auto* rig = parent.get();
        require(scene.attach(std::move(parent)) && scene.attach(std::move(missing), rig) && rejectedUndo(),
            "undo with reparented sibling changed the scene or history");
        require(scene.reparent(scene.findNode(fog)) && scene.moveBefore(*scene.findNode(fog), *scene.findNode(copy)) &&
            history.undo(scene) && scene.getRootChildren().front().get() == lamp && history.redo(scene) && history.atSavePoint(),
            "undo could not retry after restoring the original sibling");
        const auto bytes = read(file);
        require(!document.save(file) && read(file) == bytes && history.atSavePoint() && scene.detach(rig),
            "an unregistered empty node was silently lost on save");
        require(bytes.find("render-project-v4 ") == 0 && bytes.find("\nlighting 1 3\n") != std::string::npos,
            "lighting was not written as a versioned section");

        Scene other("lighting");
        auto* otherLamp = preset(other);
        const auto originalId = otherLamp->getId();
        ProjectDocument opened(other, assets, "lighting");
        const auto resaved = moved / "lighting.renderproj";
        require(opened.open(file) && other.getRootChildren().size() == 2 && !other.findNode(originalId) &&
            LightingState::capture(*other.getRootChildren()[0]) == mist &&
            LightingState::capture(*other.getRootChildren()[1]) == duplicate &&
            opened.save(resaved) && read(resaved) == bytes, "light or fog state changed after re-open");
        require(history.undo(scene) && document.hasUnsavedChanges(), "undo after save lost the dirty flag");
        const auto reject = [&](std::string data) {
            const auto bad = folder / "broken-lighting.renderproj";
            std::ofstream(bad, std::ios::binary) << data;
            require(!document.open(bad) && scene.findNode(id) == lamp && scene.findNode(fog) && scene.findNode(copy) &&
                LightingState::capture(*lamp) == edited && history.canRedo() && document.hasUnsavedChanges(),
                "failed project read partially applied light changes");
        };
        auto corrupted = bytes;
        corrupted.replace(bytes.find("preset/Spot Light"), 6, "broken");
        reject(corrupted);
        corrupted = bytes;
        corrupted.replace(bytes.find(" 3.5 "), 5, " nan ");
        reject(corrupted);
        reject(bytes + "unexpected\n");
        require(history.redo(scene) && !document.hasUnsavedChanges(), "redo after failed read lost save point");

        // 反复打开同一份文件不能重复生成灯和雾，缺段或版本错误也不能污染现场。
        require(document.open(file) && scene.getRootChildren().size() == 2 && !scene.findNode(id) &&
            document.open(file) && scene.getRootChildren().size() == 2 &&
            document.save(resaved) && read(resaved) == bytes, "reopen duplicated lights or lost deletion");
        for (auto version : {"render-project-v1", "render-project-v2", "render-project-v3"}) {
            auto invalid = bytes;
            invalid.replace(0, 17, version);
            const auto prior = folder / "prior.renderproj";
            std::ofstream(prior, std::ios::binary) << invalid;
            require(!ProjectDocument::filePreset(prior) && !document.open(prior) &&
                scene.getRootChildren().size() == 2 && !document.hasUnsavedChanges(),
                "unsupported project version was accepted");
        }
    }

    void verifyEmitterAppearance() {
        // 保留外观槽及其材质编辑，移除照明组件并从独立的预设重新打开。
        AssetManager assets(context, ".");
        const auto addLamp = [&](Scene& scene) {
            const auto emitter = addViewerPointLight(scene, assets, "Blue Point Light",
                {0, 1, 2}, {0, 0, 1}, 7.f, 4.f, {0, 0, 9});
            return scene.findNode(emitter.nodeId);
        };
        Scene scene("emitter");
        auto* lamp = addLamp(scene);
        ProjectDocument project(scene, assets, "emitter");
        auto target = MaterialTarget::capture(scene, *lamp->getMeshes().front(), MaterialScope::Instance).value();
        const auto file = folder / "emitter.renderproj";
        require(editMaterial(project.history(), scene, target, {{"roughness", .42f}}) &&
            project.lighting().remove(lamp->getId()) && !lamp->getLight() && project.history().undo(scene) &&
            lamp->getLight()->intensity == 7.f && project.history().redo(scene) && project.save(file),
            "could not remove only the illumination of a mesh emitter");
        Scene other("emitter");
        const auto* copy = addLamp(other);
        ProjectDocument reopened(other, assets, "emitter");
        require(reopened.open(file) && !copy->getLight() && extractRenderFrameInput(other).pointLights.empty() &&
            copy->getMeshes().front()->resolvedMaterial().roughness == .42f &&
            copy->getMeshes().front()->resolvedMaterial().emissiveColor.b == 9.f,
            "project restored a removed light or lost its mesh material");
    }

    void verifyFixedProject() {
        const auto fixtureFolder = folder / "fixed";
        fs::create_directories(fixtureFolder);
        const auto fixture = fixtureFolder / "saved.renderproj";
        const auto modelFile = fixtureFolder / "two copies.gltf";
        const auto roundTrip = fixtureFolder / "resaved.renderproj";
        fs::copy_file("tests/fixtures/imported-pair.renderproj", fixture);
        {
            // 固定项目记录的是 LF 版本模型的字节摘要，还原 Git 检出可能转换的行尾。
            std::ifstream input("tests/fixtures/uv_sampler.gltf");
            std::ofstream output(modelFile, std::ios::binary);
            for (std::string line; std::getline(input, line);) {
                output << line;
                if (!input.eof()) output.put('\n');
            }
            require(input.eof() && bool(output), "could not copy the fixed model fixture");
        }
        const auto verifyRestored = [](Scene& scene) {
            const auto nodes = scene.getMeshNodes();
            require(nodes.size() == 2, "fixed project lost an instance");
            const auto& first = *nodes.at(0)->getMeshes().front();
            const auto& second = *nodes.at(1)->getMeshes().front();
            require(first.sourceModel && first.sourceModel == second.sourceModel &&
                first.geometryAsset()->resource == second.geometryAsset()->resource && first.materialAsset == second.materialAsset,
                "fixed project lost shared model, mesh or material identity");
            const auto a = first.resolvedMaterial();
            const auto b = second.resolvedMaterial();
            const glm::vec3 red(1, 0, 0);
            require(a.roughness == .625f && b.roughness == .625f && a.diffuseColor == red &&
                b.diffuseColor != red && !a.emissiveMap && b.emissiveMap && !second.hasMaterialOverrides(),
                "fixed project lost a shared or instance material override");
        };
        {
            AssetManager assets(context, fixtureFolder.generic_string());
            Scene scene("fixed reopen");
            ProjectDocument project(scene, assets, "empty");
            const auto opened = project.open(fixture);
            require(opened, project.status().c_str());
            verifyRestored(scene);
            require(project.save(roundTrip), "fixed project save failed");
            require(read(roundTrip) == read(fixture), "project fields or fingerprints changed on save");
        }
        {
            AssetManager assets(context, fixtureFolder.generic_string());
            Scene scene("fixed cold round trip");
            ProjectDocument project(scene, assets, "empty");
            require(project.open(roundTrip), "saved fixed project did not reopen in a fresh asset manager");
            verifyRestored(scene);
            // 用等长的 JSON 空白替换，确保来源检查能识别原始字节变化。
            const auto sourceSize = fs::file_size(modelFile);
            auto sourceBytes = read(modelFile);
            require(!sourceBytes.empty() && sourceBytes.back() == '\n', "unexpected fixed model fixture ending");
            sourceBytes.back() = ' ';
            std::ofstream(modelFile, std::ios::binary) << sourceBytes;
            require(fs::file_size(modelFile) == sourceSize && read(modelFile) == sourceBytes,
                "could not create the same-length source witness");
            require(!project.open(fixture) && project.status().find("Model source changed") != std::string::npos,
                "a changed model was accepted by a live fixed project");
            verifyRestored(scene);
        }
        {
            AssetManager assets(context, fixtureFolder.generic_string());
            Scene scene("fixed cold changed source");
            ProjectDocument project(scene, assets, "empty");
            require(!project.open(fixture) && project.status().find("Mesh source mismatch") != std::string::npos &&
                scene.getRootChildren().empty(),
                "fixed source mismatch published candidate instances");
        }
    }

    // 运行时重排两个预设槽后仍须按原槽恢复实例覆盖。
    void verifyPresetSlots() {
        AssetManager assets(context, ".");
        Scene scene("compatibility");
        auto node = std::make_unique<SceneNode>("Sample");
        auto* mounted = node.get();
        for (int i = 0; i < 2; ++i) {
            auto mesh = std::make_unique<Mesh>();
            mesh->materialAsset = std::make_shared<MaterialAsset>();
            node->addMesh(std::move(mesh));
        }
        require(scene.attach(std::move(node)), "preset preset attachment failed");
        ProjectDocument preset(scene, assets, "preset");
        auto& first = *mounted->getMeshes()[0];
        auto& second = *mounted->getMeshes()[1];
        const auto file = folder / "preset.renderproj";
        first.materialAsset->material.roughness = .625f;
        require(first.setMaterialOverride("baseColor", glm::vec3(1, 0, 0)) && preset.save(file),
            "could not save the preset slot fixture");
        first.materialAsset->material.roughness = 1.f;
        first.resetMaterialInstance();
        require(mounted->swapMeshes(first.slotId(), second.slotId()) &&
            setMeshMaterial(preset.history(), scene, first, second.materialAsset) && preset.open(file) &&
            !preset.history().canUndo() && !first.hasMaterialBindingOverride() && first.hasMaterialOverrides() &&
            first.resolvedMaterial().roughness == .625f && first.resolvedMaterial().diffuseColor == glm::vec3(1, 0, 0) &&
            !second.hasMaterialOverrides(), "preset material section followed display order");
        require(preset.save(file) && preset.open(file) && first.resolvedMaterial().roughness == .625f,
            "preset material section did not round trip");
        const auto saved = read(file);
        const auto slot = saved.find("slot \"preset/6:Sample/0\"");
        require(slot != std::string::npos, "missing saved slot");
        const auto originalKey = saved.find("Sample/0", saved.find("Sample/0", slot) + 1);
        const auto assignedKey = saved.find("Sample/0", originalKey + 1);
        require(originalKey != std::string::npos && assignedKey != std::string::npos &&
            setMeshVisible(preset.history(), scene, first, false), "invalid binding fixture");
        for (auto position : {originalKey, assignedKey}) {
            auto invalid = saved;
            // 原始绑定指向另一个有效资产，或当前绑定指向不存在的资产，两者都应整批拒绝。
            invalid[position + 7] = position == originalKey ? '1' : '9';
            std::ofstream(file, std::ios::binary) << invalid;
            require(!preset.open(file) && !first.visible && preset.history().canUndo() &&
                !first.hasMaterialBindingOverride(), "invalid binding changed the scene");
        }
    }

    // 原目录和迁移目录使用同一相对模型名与持久身份。后续用例故意改写各自目录中的文件。
    void verifyRelocation() {
        const auto path = folder / "saved.renderproj";
        const auto source = folder / "two copies.gltf";
        const auto copy = moved / source.filename();
        const ModelSource identified{source.filename().string(), newPersistentId(), {false}};
        fs::copy_file("tests/fixtures/uv_sampler.gltf", source);
        fs::copy_file(source, copy);
        verifyModelDrop(identified);
        const auto saved = verifyAtomicSave(path, source, copy, identified);
        verifyMovedModel(path, source, copy, identified, saved);
        verifyPresetAndPlayback(path);
        verifyAnonymousNodes(source);
    }

    const glm::vec3 red{1.f, 0.f, 0.f};

    void verifyModelDrop(const ModelSource& identified) {
        AssetManager assets(context, folder.generic_string());
        Scene scene("Model drop");
        const auto model = assets.loadModelAsset(identified);
        ProjectDocument doc(scene, assets, "drop", ProjectDocument::PresetModel{model, newPersistentId()});
        const auto& mesh = *scene.getMeshNodes().front()->getMeshes().front();
        auto& history = doc.history();
        const auto drag = AssetDrag::capture(scene, mesh, AssetKind::Model, nullptr).value();
        Scene other("Other");
        ProjectDocument switched(other, assets, "other");
        using Result = AssetDropResult;
        require(switched.dropAsset(drag, nullptr).result == Result::Expired && !switched.hasUnsavedChanges() &&
            doc.dropAsset(drag, scene.getMeshNodes().front()->getMeshes().front().get()).result == Result::WrongKind &&
            !doc.hasUnsavedChanges(), "model drop crossed project or slot");
        const auto drop = doc.dropAsset(drag, nullptr);
        const auto file = folder / "drop.renderproj";
        require(drop.result == Result::Applied && drop.root && scene.getRootChildren().size() == 2 &&
            scene.getMeshNodes().back()->getMeshes().front()->sourceModel == model &&
            doc.hasUnsavedChanges() && history.undo(scene) && !scene.findNode(drop.root) &&
            !doc.hasUnsavedChanges() && history.redo(scene) && scene.findNode(drop.root) && doc.save(file),
            "model instance undo lost registration");
        const auto& added = *scene.getMeshNodes().back()->getMeshes().front();
        const auto stale = AssetDrag::capture(scene, added, AssetKind::Model, nullptr).value();
        const auto contents = read(file);
        require(history.undo(scene) && doc.hasUnsavedChanges() && history.redo(scene) && !doc.hasUnsavedChanges() &&
            doc.dropAsset(stale, nullptr).result == Result::Expired && doc.save(file) && contents == read(file),
            "reattached instance lost its persistent ID or accepted stale drop");
        Scene restored("Restore");
        ProjectDocument reopen(restored, assets, "drop");
        require(reopen.open(file) && restored.getRootChildren().size() == 2 && !reopen.hasUnsavedChanges(),
            "dropped model did not reopen");
        std::cout << "Asset drop: same runtime root " << drop.root << ", identical project bytes, two instances reopened\n";
    }

    std::string verifyAtomicSave(const fs::path& path, const fs::path& source, const fs::path& copy,
        const ModelSource& identified) {
        std::string saved;
        AssetManager assets(context, folder.generic_string());
        Scene scene("save");
        ProjectDocument project(scene, assets, "empty");
        auto model = assets.loadModelAsset(identified);
        require(!project.hasUnsavedChanges() && model && project.attachModel(*model) &&
            project.attachModel(*model) && project.hasUnsavedChanges(), "model registration did not dirty the project");
        const auto nodes = scene.getMeshNodes();
        auto& a = *nodes.at(0)->getMeshes().front();
        auto& b = *nodes.at(1)->getMeshes().front();
        auto shared = MaterialTarget::capture(scene, a, MaterialScope::Shared).value();
        auto local = MaterialTarget::capture(scene, a, MaterialScope::Instance).value();
        require(editMaterial(project.history(), scene, shared, {{"roughness", .625f}}) &&
            editMaterial(project.history(), scene, local, {{"baseColor", red}, {"map.emissive", MaterialTexture{}}}),
            "atomic save setup failed");
        if (!project.save(path)) throw std::runtime_error("initial save: " + project.status());
        require(!project.hasUnsavedChanges() && project.history().canUndo(), "save point mismatch");
        if (!project.save(path)) throw std::runtime_error("atomic replace: " + project.status());
        saved = read(path);
        // 模拟占用目标文件的读者。允许其他读取，但不允许替换，确保失败发生在最终改名时。
#ifdef _WIN32
        {
            auto& history = project.history();
            require(editMaterial(history, scene, shared, {{"roughness", .375f}}) &&
                editMaterial(history, scene, shared, {{"roughness", .5f}}) && history.undo(scene), "lock setup failed");
            const auto temporaryCount = [&] {
                std::size_t count = 0;
                for (const auto& item : fs::directory_iterator(folder)) count += item.path().extension() == ".tmp";
                return count;
            };
            const auto count = temporaryCount();
            auto* locked = _wfsopen(path.c_str(), L"rb", _SH_DENYNO);
            require(locked != nullptr, "cannot lock project destination");
            const bool replaced = project.save(path);
            std::fclose(locked);
            require(!replaced && project.status().find("Could not replace") != std::string::npos &&
                read(path) == saved && temporaryCount() == count && history.canRedo() && history.canUndo() &&
                !history.atSavePoint() && b.resolvedMaterial().roughness == .375f &&
                history.redo(scene) && history.undo(scene) && history.undo(scene) && history.atSavePoint() &&
                project.save(path) && read(path) == saved, "failed replacement lost the file, temporary or branch");
            std::cout << "Atomic replacement: locked destination preserved bytes, temp count and redo, retry passed\n";
        }
#endif
        require(!saved.empty() && saved.find(folder.generic_string()) == std::string::npos, "project paths not portable");
        require(project.history().undo(scene) && project.hasUnsavedChanges() && !a.hasMaterialOverrides() &&
            project.open(path) && !project.hasUnsavedChanges() &&
            a.resolvedMaterial().diffuseColor == red && !b.hasMaterialOverrides() && !project.history().canRedo(),
            "same-document reload failed");
        WorkbenchSelection selection;
        selection.choose(scene, {nodes[0]->getId(), a.slotId()});
        const auto preserved = [&] {
            selection.sync(scene);
            return selection.primary().mesh(scene) == &a && scene.getMeshNodes().size() == 2 &&
                a.resolvedMaterial().diffuseColor == red && !b.hasMaterialOverrides() &&
                read(path) == saved && project.history().atSavePoint() && project.history().canRedo();
        };
        const auto imagePath = folder / "paint.ppm";
        std::ofstream(imagePath, std::ios::binary) << "P6\n1 1\n255\nRGB";
        const auto image = assets.loadTexture2D("paint.ppm", true);
        const auto painted = folder / "paint.renderproj";
        auto brush = MaterialTarget::capture(scene, a, MaterialScope::Instance).value();
        require(image && editMaterial(project.history(), scene, brush, {{"map.baseColor", image}}) &&
            project.save(painted) && project.history().undo(scene) && project.save(path) && preserved(),
            "missing texture guard setup failed");
        const auto paintBytes = read(painted);
        fs::remove(imagePath);
        require(!project.open(painted) && project.missingAsset() &&
            project.missingAsset()->kind == ProjectDocument::MissingAsset::Kind::Image &&
            project.missingAsset()->uri == "paint.ppm" && read(painted) == paintBytes && preserved(),
            "missing texture consumed the history or replaced the scene");
        const auto broken = folder / "malformed.renderproj";
        auto unquoted = saved;
        unquoted.replace(unquoted.find("\"empty\""), 7, "empty");
        std::ofstream(broken, std::ios::binary) << unquoted;
        require(!ProjectDocument::filePreset(broken) && !project.open(broken) && !project.missingAsset() &&
            preserved(), "unquoted preset accepted or stale missing asset retained");
        std::ofstream(broken, std::ios::binary) << saved.substr(0, saved.size() - 3);
        require(!project.open(broken) && !project.missingAsset() && preserved(),
            "truncated document reported a missing file or changed live data");
        std::ofstream(imagePath, std::ios::binary) << "P6\n1 1\n255\nRGB";
        {
            AssetManager otherAssets(context, folder.generic_string());
            Scene retry("retry");
            ProjectDocument fresh(retry, otherAssets, "empty");
            require(fresh.open(painted) && !fresh.missingAsset() && retry.getMeshNodes().size() == 2 &&
                retry.getMeshNodes()[0]->getMeshes().front()->resolvedMaterial().diffuseMap &&
                read(painted) == paintBytes, "restored image did not load in a new asset manager");
        }
        fs::remove(source);
        require(!project.open(path) && project.missingAsset() &&
            project.missingAsset()->kind == ProjectDocument::MissingAsset::Kind::Model &&
            project.missingAsset()->uri == identified.path && preserved(), "missing model did not leave a diagnostic");
        std::cout << "Missing model/image and truncated file: selection, history, saved bytes retained, image retried\n";
        require(editMaterial(project.history(), scene, shared, {{"roughness", .25f}}) &&
            !project.save(path) && project.hasUnsavedChanges() && read(path) == saved &&
            project.history().undo(scene) && !project.hasUnsavedChanges(),
            "failed save modified the previous file or checkpoint");
        const auto removed = scene.detach(nodes[0]);
        fs::copy_file(copy, source);
        require(removed && !project.open(path) && !b.hasMaterialOverrides(), "missing object rebound by order");
        return saved;
    }

    void verifyMovedModel(const fs::path& path, const fs::path& source, const fs::path& copy,
        const ModelSource& identified, const std::string& saved) {
        AssetManager assets(context, moved.generic_string());
        Scene scene("reopen");
        ProjectDocument reopened(scene, assets, "empty");
        const auto target = moved / path.filename();
        std::ofstream(target, std::ios::binary) << saved << "broken";
        require(!reopened.open(target) && scene.getRootChildren().empty(), "invalid project left attached objects");
        std::ofstream(target, std::ios::binary) << saved;
        // 仅改变具名模型的文件内容，不改变模型路径、资产 ID、网格名或顶点。
        std::ofstream(copy, std::ios::app | std::ios::binary) << " ";
        require(!reopened.open(target) && scene.getRootChildren().empty() &&
            reopened.status().find("Mesh source mismatch at instance/") != std::string::npos,
            "named model source version mismatch was ignored");
        fs::copy_file(source, copy, fs::copy_options::overwrite_existing);
        require(reopened.open(target) && scene.getRootChildren().size() == 2, "fresh project failed to reopen");
        const auto nodes = scene.getMeshNodes();
        auto& a = *nodes.at(0)->getMeshes().front();
        auto& b = *nodes.at(1)->getMeshes().front();
        require(a.sourceModel->version.assetId == identified.id && !a.sourceModel->version.options.flipUVs &&
            a.geometryAsset()->resource == b.geometryAsset()->resource && a.materialAsset == b.materialAsset &&
            a.resolvedMaterial().diffuseColor == red && b.resolvedMaterial().diffuseColor != red &&
            !a.resolvedMaterial().emissiveMap && b.resolvedMaterial().emissiveMap &&
            a.resolvedMaterial().roughness == .625f && b.resolvedMaterial().roughness == .625f,
            "project mixed instance and shared state");
        auto shared = MaterialTarget::capture(scene, b, MaterialScope::Shared).value();
        require(editMaterial(reopened.history(), scene, shared, {{"roughness", .25f}}) &&
            a.resolvedMaterial().roughness == .25f && reopened.history().undo(scene) &&
            a.resolvedMaterial().roughness == .625f, "reopened project did not inherit or undo");
    }

    void verifyPresetAndPlayback(const fs::path& path) {
        AssetManager assets(context, ".");
        Scene scene("floor");
        auto* mesh = createViewerFloor(scene, assets);
        ProjectDocument project(scene, assets, "floor");
        auto target = MaterialTarget::capture(scene, *mesh, MaterialScope::Instance).value();
        const auto floor = folder / "floor.renderproj";
        require(editMaterial(project.history(), scene, target, {{"baseColor", red}}) && project.save(floor) &&
            project.history().undo(scene) && project.open(floor) && mesh->resolvedMaterial().diffuseColor == red &&
            !project.open(path), "preset restore or mismatch handling failed");
        const auto fileBeforeEdit = read(floor);
        auto& node = *scene.getMeshNodes().front();
        auto& transform = node.getTransform();
        const auto before = transform.localPosition();
        const auto editNode = [&](const glm::vec3& position, bool visible) {
            NodeTransform value(node);
            value.position = position;
            value.visible = visible;
            require(project.transforms().previewLocal({node.getId()}, value) &&
                project.transforms().finish(true), "node transform command failed");
        };
        editNode(before, false);
        editNode(before + glm::vec3(1.f, 0.f, 0.f), false);
        require(project.hasUnstoredSceneEdits() && project.hasUnsavedChanges(), "changed node passed as saved");
        require(project.history().undo(scene) && transform.localPosition() == before && !node.isVisibleSelf() &&
            project.hasUnstoredSceneEdits() && project.hasUnsavedChanges(), "partially restored node passed as clean");
        require(project.history().undo(scene) && node.isVisibleSelf(), "visibility undo failed");
        require(!project.hasUnstoredSceneEdits() && !project.hasUnsavedChanges() && project.save(floor),
            "restoring the complete node left unsaved edits");
        require(read(floor) == fileBeforeEdit, "restoring the same values changed file data");
        editNode(before + glm::vec3(1, 0, 0), false);
        require(project.save(floor) && !project.hasUnsavedChanges(), "ordinary floor save rejected");
        editNode(before, true);
        require(project.open(floor) && !node.isVisibleSelf() && transform.localPosition().x == before.x + 1.f &&
            !project.hasUnsavedChanges(), "ordinary floor save lost data");
        editNode(before, true);

        const auto animated = assets.loadModelAsset("tests/fixtures/two_joints_morph.gltf");
        require(animated && project.attachModel(*animated) && project.save(floor) && !project.hasUnsavedChanges(),
            "could not save animated fixture");
        const auto root = scene.getRootChildren().back()->getId();
        ModelPlaybackState playback;
        playback.sample.first = ModelClipSample{0, .25};
        playback.playing = true;
        playback.morphOverrides[{animated->animations.at(0).tracks.at(1).node, 0, 0}] = .75f;
        require(scene.setModelPlayback(root, playback) && scene.advanceModelPlaybacks(.25) == 1 &&
            !project.hasUnsavedChanges(), "session playback or morph dirtied the project");
        auto* joint = scene.findModelNode(root, animated->animations.at(0).tracks.at(1).node);
        require(joint && joint->getId() != root && !project.reparent({joint->getId()}, 0, ProjectDocument::Keep::Local) &&
            !project.hasUnsavedChanges(), "detached an animated joint");
        auto* originalParent = joint->getParent();
        const auto originalFile = read(floor);
        require(scene.reparent(joint) && !project.save(floor) && read(floor) == originalFile &&
            scene.reparent(joint, originalParent), "external skeleton change silently saved");
        const auto pose = scene.modelPlayback(root)->pose();
        require(project.reparent({root}, node.getId(), ProjectDocument::Keep::Local) &&
            scene.modelPlayback(root)->pose() == pose && project.history().undo(scene) && !project.hasUnsavedChanges(),
            "moving the complete instance lost animation or save point");
        const auto copied = project.duplicateObject(root);
        require(copied && !project.duplicateObject(joint->getId()) && !project.removeObject(joint->getId()) &&
            scene.modelPlayback(copied) != scene.modelPlayback(root) &&
            scene.modelPlayback(copied)->state().morphOverrides == playback.morphOverrides &&
            scene.findModelNode(copied, animated->animations.at(0).tracks.at(1).node) != joint &&
            scene.stepModelPlayback(copied, .25) && scene.modelPlayback(root)->pose() == pose &&
            scene.modelPlayback(copied)->pose() != pose && project.history().undo(scene) && !scene.findNode(copied),
            "copied skeleton referenced the old playback");
        auto& history = project.history();
        const auto beforeClock = scene.modelPlayback(root)->state();
        auto edit = beforeClock;
        edit.playing = false;
        edit.looping = false;
        edit.rate = 1.25;
        edit.sample.first->seconds = .125;
        edit.sample.second = ModelClipSample{1, .25};
        edit.sample.blend = .375f;
        auto& drag = project.playbackPreview();
        require(drag.update(root, edit) && !project.save(floor) && !history.undo(scene) && drag.finish(false) &&
            !project.hasUnsavedChanges() && history.canRedo() && scene.modelPlayback(root)->state().rate == beforeClock.rate,
            "cancelled playback edit lost redo");
        require(drag.update(root, edit), "playback edit refused");
        edit.sample.first->seconds = .375;
        edit.morphOverrides.begin()->second = -.35f;
        require(drag.update(root, edit) && drag.finish(true) && history.undo(scene) &&
            scene.modelPlayback(root)->state().rate == beforeClock.rate && !project.hasUnsavedChanges() &&
            history.redo(scene) && project.hasUnsavedChanges() && project.save(floor),
            "animation gesture did not merge or save");
        const auto savedAnimation = read(floor);
        const auto sample = scene.modelPlayback(root)->pose();
        auto invalidEdit = edit;
        invalidEdit.sample.first->seconds = 1.e10;
        require(!editPlayback(history, scene, root, invalidEdit) && history.atSavePoint(),
            "out-of-range time was clamped into the project");
        const auto cold = folder / "bad-playback.renderproj";
        const auto reject = [&](const std::string& from, const std::string& to) {
            auto damaged = savedAnimation;
            const auto field = damaged.find(from, damaged.find("animation 1 "));
            require(field != std::string::npos, "animation record missing");
            damaged.replace(field, from.size(), to);
            std::ofstream(cold, std::ios::binary) << damaged;
            require(!project.open(cold) && history.atSavePoint() && history.canUndo() &&
                scene.modelPlayback(root)->pose() == sample && read(floor) == savedAnimation,
                "broken playback replaced current state");
        };
        reject("clip/", "missing/");
        reject("morph/", "missing/");
        reject(" 1.25 ", " nan ");
        reject(" 1.25 ", " 1.25 2 ");
        Scene restored("Playback");
        createViewerFloor(restored, assets);
        ProjectDocument opened(restored, assets, "floor");
        require(opened.open(floor) && restored.getRootChildren().size() == 2, "cannot restore animation");
        const auto played = restored.getRootChildren().back()->getId();
        const auto* player = restored.modelPlayback(played);
        require(player && player->state().sample.first && player->state().sample.second &&
            player->state().sample.first->seconds == .375 && player->state().sample.second->clip == 1 &&
            player->state().sample.second->seconds == .25 && player->state().sample.blend == .375f &&
            player->state().rate == 1.25 && !player->state().looping && !player->state().playing &&
            player->state().morphOverrides == edit.morphOverrides && player->pose()->nodes.size() == sample->nodes.size(),
            "playback state or morph binding changed on reopen");
        for (std::size_t i = 0; i < sample->nodes.size(); ++i)
            require(player->pose()->nodes[i].local == sample->nodes[i].local &&
                player->pose()->nodes[i].morphWeights == sample->nodes[i].morphWeights,
                "double-baked animation or missing morph weight");
        auto running = edit;
        running.playing = true;
        auto& replay = opened.history();
        require(editPlayback(replay, restored, played, running) && opened.save(cold) &&
            restored.advanceModelPlaybacks(100.) == 1 && !player->state().playing &&
            !opened.hasUnsavedChanges(), "natural end dirtied playback");
        auto stopped = player->state();
        stopped.rate = 2.;
        require(editPlayback(replay, restored, played, stopped) && replay.undo(restored) && replay.canRedo() &&
            replay.atSavePoint(), "end frame no-op setup failed");
        const auto last = player->stepped(1. / 30.);
        require(last && editPlayback(replay, restored, played, *last) && replay.canRedo() && !opened.hasUnsavedChanges(),
            "end frame step changed history");
        require(replay.undo(restored) &&
            replay.redo(restored) && replay.redo(restored) && !player->state().playing && player->state().rate == 2.,
            "natural end broke playback redo");
        const auto fixed = folder / "fixed.renderproj";
        require(opened.save(fixed), "fixed sampling setup failed");
        const auto configured = read(fixed);
        const auto endPose = player->pose();
        require(restored.samplePlaybackAt(played, 0.) && player->pose() != endPose &&
            player->state().sample.first->seconds == stopped.sample.first->seconds &&
            player->state().sample.second->seconds == stopped.sample.second->seconds &&
            player->state().morphOverrides == stopped.morphOverrides && player->state().rate == 2. &&
            !player->state().looping && opened.save(fixed) && read(fixed) == configured &&
            restored.setModelPlayback(played, stopped) && player->pose()->nodes[0].local == endPose->nodes[0].local,
            "capture time overwrote project playback configuration");
        require(restored.samplePlaybackAt(played, 0.), "cannot sample fixed display pose");
        const auto previewPose = player->pose();
        const auto generation = restored.findNode(played)->motionGeneration();
        // 固定采集姿态与存档中的时间轴不同，零步长和乘速溢出都不能发布后者。
        const auto overflow = std::numeric_limits<double>::max();
        require(restored.stepModelPlayback(played, 0.) && player->pose() == previewPose &&
            !player->stepped(overflow) && !restored.stepModelPlayback(played, overflow) &&
            player->pose() == previewPose && restored.findNode(played)->motionGeneration() == generation,
            "zero or overflowing step replaced the captured pose");
        require(opened.playbackPreview().update(played, edit) && opened.playbackPreview().finish(false) &&
            restored.modelPlayback(played)->pose() == previewPose && !opened.hasUnsavedChanges(),
            "preview cancellation lost the fixed display pose");
        std::cout << "Playback: two clips, independent times, sample and morph exact, invalid keys rejected, end redo passed\n";
    }

    void verifyAnonymousNodes(const fs::path& source) {
        AssetManager assets(context, folder.generic_string());
        const auto file = folder / "anonymous.renderproj";
        const auto original = read("tests/fixtures/uv_sampler.gltf");
        const auto writeNodes = [&](bool reverse) {
            auto json = original;
            const auto first = json.find(R"("nodes":)");
            const auto last = json.find(R"("scenes":)", first);
            // 两个匿名父节点的具名子节点使用同一具名网格，只有父节点位置能区分左右。
            const auto side = [](int x) { return R"({"translation":[)" + std::to_string(x) + ",0,0],"; };
            const auto nodes = R"("nodes":[{"name":"Root","children":[1,2]},)" +
                side(reverse ? 2 : -2) + R"("children":[3]},)" + side(reverse ? -2 : 2) +
                R"("children":[4]},{"name":"Child","mesh":0},{"name":"Child","mesh":0}],)";
            json.replace(first, last - first, nodes);
            std::ofstream(source, std::ios::binary) << json;
        };
        writeNodes(false);
        auto model = assets.loadModelAsset(source.filename().string());
        Scene scene("anonymous");
        ProjectDocument doc(scene, assets, "anonymous");
        require(model && model->root->children.at(0)->generatedName &&
            !model->meshes.front()->meshKey.empty() && !model->meshes.front()->materialKey.empty() &&
            doc.attachModel(*model), "anonymous node fixture failed");
        auto* left = scene.getMeshNodes().at(0);
        auto& mesh = *left->getMeshes().front();
        require(mesh.setMaterialOverride("baseColor", red) && doc.save(file), "anonymous save failed");
        const auto before = read(file);
        left->SetName("Renamed");
        require(!doc.save(file) && read(file) == before, "renamed node overwrote a valid document");
        left->SetName("Child");
        left->addMesh(std::make_unique<Mesh>(mesh));
        require(!doc.save(file) && read(file) == before, "additional slot overwrote a valid document");
        for (bool reverse : {false, true}) {
            writeNodes(reverse);
            AssetManager fresh(context, folder.generic_string());
            Scene opened("anonymous");
            ProjectDocument project(opened, fresh, "anonymous");
            if (reverse) {
                require(!project.open(file) && opened.getRootChildren().empty(), "anonymous reorder retargeted an edit");
            } else {
                require(project.open(file) && opened.getMeshNodes().at(0)->getMeshes().front()->resolvedMaterial().diffuseColor == red &&
                    !opened.getMeshNodes().at(1)->getMeshes().front()->hasMaterialOverrides(), "anonymous reload failed");
            }
        }
    }
};
}

static void verifyProjectDocument(FaultInjectingContext& context) {
    project_document_tests::ProjectCases(context).run();
    std::cout << "Project saved, replaced, rolled back and reopened under moved root with two instances\n";
}

static void verifyNonFiniteMaterialSection(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    Scene scene("Legacy material");
    auto asset = std::make_shared<MaterialAsset>();
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    asset->material.roughness = nan;
    asset->material.emissiveColor = {nan, .2f, .3f};
    asset->material.normalUV.rotation = nan;
    const auto base = asset->material;
    auto node = std::make_unique<SceneNode>();
    for (int i = 0; i < 2; ++i) {
        auto mesh = std::make_unique<Mesh>();
        mesh->materialAsset = asset;
        node->addMesh(std::move(mesh));
    }
    auto& a = *node->getMeshes()[0];
    auto& b = *node->getMeshes()[1];
    require(scene.attach(std::move(node)), "legacy setup failed");
    ProjectMaterials section;
    EditHistory history;
    a.materialInstance = std::make_shared<MaterialInstance>(asset);
    auto mismatch = base;
    mismatch.emissiveColor.g = .5f;
    const auto target = MaterialTarget::capture(scene, a, MaterialScope::Shared).value();
    require(editMaterial(history, scene, target, {{"roughness", .5f}}) &&
        section.bind(scene, a, "a", "shared", base) && !section.bind(scene, b, "b", "shared", mismatch) &&
        section.bind(scene, b, "b", "shared", base), "old NaN confused shared binding");
    std::stringstream file;
    require(section.write(file, scene, assets) && file.str().find("emissive") == std::string::npos &&
        file.str().find("uv.normal") == std::string::npos, "unchanged legacy NaN serialized");
    asset->material.name = "Current name";
    require(history.undo(scene) && std::isnan(asset->material.roughness) &&
        section.restore(file, scene, assets, history) && asset->material.roughness == .5f &&
        a.resolvedMaterial().roughness == .5f && std::isnan(asset->material.emissiveColor.r) &&
        asset->material.name == "Current name",
        "legacy correction or metadata lost");
}

static void verifyPlaybackBlendEndpoints(Scene& scene, SceneNode::Id root, const SceneNode& joint) {
    const auto state = [&](float blend, bool looping, ModelClipSample first, ModelClipSample second) {
        require(scene.setModelPlayback(root, {{first, second, blend}, 1., true, looping}),
            "could not configure the blend boundary fixture");
    };
    const auto current = [&]() -> const ModelPlaybackState& { return scene.modelPlayback(root)->state(); };

    for (const auto blend : {0.f, 1.f}) {
        const bool selectsFirst = blend == 0.f;
        state(blend, false, {1, selectsFirst ? .875 : .25}, {1, selectsFirst ? .25 : .875});
        require(scene.advanceModelPlaybacks(.25) == 1 && !current().playing &&
            current().sample.first->seconds == (selectsFirst ? 1. : .25) &&
            current().sample.second->seconds == (selectsFirst ? .25 : 1.),
            "non-contributing clip prevented stopping at the selected last key");

        state(blend, true, {1, selectsFirst ? .25 : .875}, {1, selectsFirst ? .875 : .25});
        const auto generation = joint.motionGeneration();
        require(scene.advanceModelPlaybacks(.25) == 1 && current().playing && joint.motionGeneration() == generation &&
            current().sample.first->seconds == (selectsFirst ? .5 : .875) &&
            current().sample.second->seconds == (selectsFirst ? .875 : .5),
            "non-contributing clip invalidated history during continuous visible playback");
        auto hiddenSeek = current();
        auto& inactive = selectsFirst ? hiddenSeek.sample.second : hiddenSeek.sample.first;
        inactive->seconds = .125;
        const auto pose = scene.modelPlayback(root)->pose();
        require(scene.setModelPlayback(root, hiddenSeek) && scene.modelPlayback(root)->pose() == pose &&
            joint.motionGeneration() == generation, "seeking a non-contributing clip invalidated the current pose");
    }

    state(.5f, false, {1, .875}, {2, .25});
    require(scene.advanceModelPlaybacks(.25) == 1 && current().playing &&
        current().sample.first->seconds == 1. && current().sample.second->seconds == .5 &&
        scene.advanceModelPlaybacks(.75) == 1 && !current().playing && current().sample.second->seconds == 1.25,
        "two contributing clips did not continue until both timelines reached their end");
    state(.5f, true, {1, .25}, {1, .875});
    const auto generation = joint.motionGeneration();
    require(scene.advanceModelPlaybacks(.25) == 1 && current().sample.first->seconds == .5 &&
        current().sample.second->seconds == .125 && joint.motionGeneration() != generation,
        "the second contributing clip looped without invalidating the prior mixed pose");
}

static void verifyAuthoredRootPalette(FaultInjectingContext& context) {
    namespace fs = std::filesystem;
    const auto source = fs::path("tests/fixtures/two_joints_morph.gltf");
    std::ifstream input(source);
    std::string json{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    const std::string root = "\"name\": \"Model\",";
    const auto start = json.find(root);
    require(start != std::string::npos, "could not locate the deformation source root");
    json.insert(start + root.size(), "\n      \"translation\": [100000000, 0, 0],");
    fs::create_directories("logs/material-regression");
    const auto fixture = fs::path("logs/material-regression/root-palette.gltf");
    std::ofstream(fixture) << json;
    AssetManager assets(context, ".");
    const auto model = assets.loadModelAsset(fixture.generic_string());
    Scene scene("authored root palette");
    require(model && model->root->localTransform[3].x == 1e8f && scene.attachModel(*model, scene.getInstanceId()),
        "could not attach the glTF fixture with a distant authored root");
    const auto id = scene.getRootChildren().front()->getId();
    const auto meshIndex = model->animations.at(0).tracks.at(1).node;
    const auto* node = scene.findModelNode(id, meshIndex);
    require(node, "could not resolve the distant root mesh node");
    const auto paletteX = [&]() {
        const auto frame = extractRenderFrameInput(scene);
        const auto draw = std::find_if(frame.instances.begin(), frame.instances.end(), [&](const auto& entry) {
            return entry.key && entry.key->node == node->getId();
        });
        require(draw != frame.instances.end() && draw->deformation && draw->deformation->pose,
            "distant root palette was missing from the scene frame");
        return draw->deformation->pose->joints.at(0)[3].x;
    };
    const auto rest = paletteX();
    ModelPlaybackState state;
    state.sample.first = ModelClipSample{0, 1.};
    require(scene.setModelPlayback(id, state), "could not select the translated joint key");
    const auto posed = paletteX();
    // 同一个源根偏移不应改变网格 T3 与关节 T4、T5 的相对位移。
    std::cout << "Authored root T(100000000) palette: rest " << rest << ", posed " << posed << '\n';
    require(rest == 0.f && posed == 1.f, "rounding the authored root lost relative joint motion");
}

// 以像素为单位读回发光轮廓的水平质心，验证最终蒙皮绘制也继承放置矩阵。
static double silhouetteCenterX(RenderContext& context, const Texture2D* color, int width, int height) {
    const auto pixels = readColor(context, color);
    require(pixels.size() == width * height, "unexpected vampire framebuffer extent");
    double sum = 0.;
    int count = 0;
    for (int i = 0; i < width * height; ++i) {
        if (pixels[i].r < 2.f) continue;
        sum += i % width;
        ++count;
    }
    require(count > 100, "vampire silhouette not visible");
    return sum / count;
}

static void verifySkinnedPlacement() {
    // 使用独立上下文尺寸，避免改变其余渲染回归的 64×64 视口。
    constexpr int width = 256, height = 192;
    OpenGLRenderContext context;
    context.windowsWidth = width;
    context.windowsHeight = height;
    AssetManager assets(context, ".");
    Scene scene("Skinned placement");
    ProjectDocument document(scene, assets, "vampire");
    const auto asset = assets.loadModelAsset("resources/objects/vampire/dancing_vampire.dae");
    require(asset && document.attachModel(*asset), "vampire import failed");
    auto& root = *scene.getRootChildren().front();
    auto& carrier = *scene.getMeshNodes().front();
    auto& mesh = *carrier.getMeshes().front();
    ModelPlaybackState state;
    state.sample.first = ModelClipSample{0, .5};
    require(mesh.geometryAsset()->hasSkin && &carrier != &root &&
        scene.setModelPlayback(root.getId(), state), "expected a separately attached skinned mesh");

    const auto bounds = [&] {
        scene.updateWorldTransforms();
        const auto result = scene.visibleWorldBounds(carrier, &mesh);
        require(result.isValid(), "missing deformed vampire bounds");
        return result;
    };
    const auto before = bounds();
    const NodeTransform initial(root), local(carrier);
    const auto extent = glm::length(before.max - before.min);
    // 只用发光红色隔离实际蒙皮轮廓，避免灯光和背景影响质心。预期位移由未抖动投影计算。
    require(mesh.setMaterialOverride("alphaMode", MaterialAlphaMode::Opaque) &&
        mesh.setMaterialOverride("opacity", 1.f) && mesh.setMaterialOverride("map.emissive", MaterialTexture{}) &&
        mesh.setMaterialOverride("emissive", glm::vec3(3, 0, 0)) &&
        mesh.setMaterialOverride("doubleSided", true), "cannot highlight vampire silhouette");
    Renderer renderer(context, assets);
    const auto center = before.center();
    Camera camera(center + glm::vec3(0, 0, 2.f * extent));
    const glm::vec2 viewport(width, height);
    const auto picked = scene.pickViewport(camera.getView(float(width) / height), .5f * viewport, viewport);
    require(picked && picked->node == carrier.getId() && picked->slot == mesh.slotId(), "viewport missed the skin");
    const SelectionItem hit{picked->node, picked->slot};
    const SelectionItem tree{carrier.getId()};
    const SelectionItem instance{root.getId()};
    require(hit.transformNode(scene) == &root && tree.transformNode(scene) == &root &&
        instance.transformNode(scene) == &root && hit.mesh(scene) == &mesh, "placement lost the selected slot");
    const auto centroid = [&] {
        return silhouetteCenterX(context, renderer.renderFrame(scene, camera).color, width, height);
    };
    const auto baseline = centroid();
    const auto offset = extent * .25f;
    const TransformDelta move{TransformTool::Translate, {}, {1, 0, 0}, offset, false};
    auto& edits = document.transforms();
    require(edits.beginPlacement({hit}) && edits.preview(move) && edits.finish(true), "placement was rejected");
    const auto after = bounds();
    std::cout << "Vampire X expected displacement=" << offset << ", deformed=" << after.min.x - before.min.x << '\n';
    const auto projected = camera.getView(float(width) / height).viewProjection();
    const auto screenX = [&](float x) {
        const auto clip = projected * glm::vec4(center + glm::vec3(x, 0, 0), 1);
        return .5f * width * clip.x / clip.w;
    };
    const auto actual = centroid() - baseline;
    const auto expected = screenX(offset) - screenX(0);
    std::cout << "Vampire projected displacement=" << expected << ", rendered=" << actual << '\n';
    const auto close = [extent](float a, float b) { return std::abs(a - b) < extent * .0001f; };
    auto& history = document.history();
    require(close(after.min.x - before.min.x, offset) && std::abs(actual - expected) < 2. &&
        NodeTransform(carrier) == local && hit.mesh(scene) == &mesh && history.undo(scene) &&
        NodeTransform(root) == initial && std::abs(centroid() - baseline) < .1 &&
        history.redo(scene) && close(bounds().max.x, after.max.x) && history.undo(scene),
        "moving or undoing the picked mesh did not move the rendered skin");

    // Z 轴正转四分之一圈，原最高点变成最左点。根和槽混选也只能旋转一次。
    require(edits.beginPlacement({instance, hit}) && edits.matches({instance, hit}) &&
        edits.preview({TransformTool::Rotate, {}, {0, 0, 1}, 90.f, false}) && edits.finish(true) &&
        close(bounds().min.x, -before.max.y) && history.undo(scene), "mixed selection rotated the skin incorrectly");
    require(edits.beginPlacement({tree}) && edits.preview({TransformTool::Scale, {}, {}, 1.5f, false}) &&
        edits.finish(true) && close(bounds().max.y, before.max.y * 1.5f) && history.undo(scene),
        "tree selection did not scale the character");
    require(edits.beginPlacement({hit}) && edits.preview(move), "cannot preview placement");
    mesh.visible = false;
    require(!edits.finish(true) && NodeTransform(root) == initial, "hidden slot failed to cancel placement");
    mesh.visible = true;
    require(edits.setVisible(carrier, false) && root.isVisibleSelf() && !carrier.isVisibleSelf() &&
        history.undo(scene), "slot node visibility was promoted to the whole instance");

    state.playing = true;
    auto placed = initial;
    placed.position.x += offset;
    require(scene.setModelPlayback(root.getId(), state) && edits.previewPlacementLocal(hit, placed) &&
        edits.finish(true) && scene.advanceModelPlaybacks(.1) == 1 && NodeTransform(root) == placed &&
        NodeTransform(carrier) == local, "playback overwrote the inspector placement");
    const auto playing = bounds();
    require(history.undo(scene) && close(playing.min.x - bounds().min.x, offset) && history.redo(scene),
        "undo used a stale pose while playing");
    const auto file = std::filesystem::path("logs") / (newPersistentId() + ".renderproj");
    Scene restored("Restored actor");
    ProjectDocument reopened(restored, assets, "vampire");
    require(document.save(file), "could not save character placement");
    const bool opened = reopened.open(file);
    std::filesystem::remove(file);
    require(opened && !reopened.missingAsset() && restored.getRootChildren().size() == 1 &&
        restored.getMeshNodes().size() == 1 && NodeTransform(*restored.getRootChildren().front()) == placed &&
        NodeTransform(*restored.getMeshNodes().front()) == local, "character placement did not survive reopening");
}

static void verifySharedSkinExtraction(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    const auto model = assets.loadModelAsset("resources/objects/windtide/townsfolk/Warden.glb");
    Scene scene("Shared skin extraction");
    require(model && scene.attachModel(*model, scene.getInstanceId()) && scene.attachModel(*model, scene.getInstanceId()),
        "could not load two multi-part guards");
    ModelPlaybackState state;
    state.sample.first = ModelClipSample{0, .37};
    require(scene.setModelPlayback(scene.getRootChildren()[1]->getId(), state), "could not offset second guard");
    const auto carriers = scene.getMeshNodes();
    require(carriers.size() >= 6, "expected separately attached guard parts");
    // 修改其中一件装备的局部坐标。逐槽独立求姿不经过帧内缓存，作为批量提取的参考。
    carriers[1]->getTransform().setLocalPosition({.2f, 0.f, 0.f});
    const auto frame = extractRenderFrameInput(scene);
    require(frame.instances.size() == carriers.size(), "missing guard parts");
    for (const auto& item : frame.instances) {
        const auto* node = scene.findNode(item.key->node);
        const auto& mesh = *node->findMesh(item.key->submesh);
        const auto expected = scene.modelMeshPose(*node, mesh);
        require(expected && !expected->joints.empty() && item.deformation && item.deformation->pose &&
            item.deformation->pose->joints == expected->joints, "shared palette used another placement or actor");
    }
}

static void verifyModelPlayback(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    const auto model = assets.loadModelAsset("tests/fixtures/two_joints_morph.gltf");
    Scene scene("model playback");
    require(model && scene.attachModel(*model, scene.getInstanceId()) && scene.attachModel(*model, scene.getInstanceId()),
        "could not attach two imported animation instances");
    auto& a = *scene.getRootChildren()[0];
    auto& b = *scene.getRootChildren()[1];
    const auto left = a.getId();
    const auto right = b.getId();
    a.getTransform().setLocalPosition({10.f, 0.f, 0.f});
    b.getTransform().setLocalPosition({20.f, 0.f, 0.f});
    const auto jointIndex = model->animations.at(1).tracks.at(0).node;
    auto* jointA = scene.findModelNode(left, jointIndex);
    auto* jointB = scene.findModelNode(right, jointIndex);
    require(jointA && jointB && jointA != jointB, "independent scene nodes were not instantiated");
    const auto* playbackA = scene.modelPlayback(jointA->getId());
    const auto* playbackB = scene.modelPlayback(jointB->getId());
    require(playbackA && playbackB && &playbackA->asset() == &playbackB->asset() &&
        scene.modelPlaybackRootId(jointA->getId()) == left && scene.modelPlaybackRootId(jointB->getId()) == right,
        "instance nodes could not resolve their own playback and shared source");
    const auto meshIndex = model->animations.at(0).tracks.at(1).node;
    const auto* meshNodeA = scene.findModelNode(left, meshIndex);
    const auto* meshNodeB = scene.findModelNode(right, meshIndex);
    require(meshNodeA && meshNodeB && !meshNodeA->getMeshes().empty() && !meshNodeB->getMeshes().empty(),
        "animated mesh nodes did not retain their uploaded geometry slots");
    const auto& meshA = *meshNodeA->getMeshes().front();
    const auto& meshB = *meshNodeB->getMeshes().front();
    require(meshA.geometryAsset()->resource && meshA.geometryAsset()->resource == meshB.geometryAsset()->resource, "animation instances duplicated their source geometry");

    ModelPlaybackState first;
    first.sample.first = ModelClipSample{1, 0.};
    first.playing = true;
    auto second = first;
    second.looping = false;
    second.sample.first->seconds = .5;
    require(scene.setModelPlayback(left, first) && scene.setModelPlayback(right, second), "could not select source clips");
    require(scene.advanceModelPlaybacks(.25) == 2, "animation instances did not both advance");
    const auto frame = extractRenderFrameInput(scene);
    // 局部 X 各为 1.25 和 1.75，加各自父级 3 及实例放置 10 或 20。
    require(jointA->getTransform().worldMatrix()[3].x == 14.25f && jointB->getTransform().worldMatrix()[3].x == 24.75f &&
        frame.instances.size() == 6, "per-instance time or composed world transform was shared or misplaced");
    const auto snapshot = [&](const SceneNode& posed) {
        return std::find_if(frame.instances.begin(), frame.instances.end(), [&](const auto& draw) {
            return draw.key && draw.key->node == posed.getId();
        });
    };
    const auto frameA = snapshot(*meshNodeA);
    const auto frameB = snapshot(*meshNodeB);
    require(frameA != frame.instances.end() && frameB != frame.instances.end() &&
        frameA->deformation && frameB->deformation && frameA->deformation->pose && frameB->deformation->pose,
        "frame extraction lost the imported instance deformation");
    const auto& poseA = *frameA->deformation->pose;
    const auto& poseB = *frameB->deformation->pose;
    // 网格局部关节位移为 -0.75 与 -0.25。顶点 3 有 X=5 的 morph 增量，初始权重 0.25。
    require(poseA.joints.at(1)[3].x == -.75f && poseB.joints.at(1)[3].x == -.25f &&
        deformMeshVertex(*frameA->deformation->geometry, poseA, 3).value().position.x == 2.5f &&
        deformMeshVertex(*frameB->deformation->geometry, poseB, 3).value().position.x == 3.f,
        "per-instance frame snapshot used the wrong inverse mesh pose or geometry source");
    {
        // 第一个面使用关节 0，第二个面使用 1 和 0。容量为 2 时应在第三个面前换批。
        MeshAsset split;
        auto skin = std::make_shared<MeshDeformation>();
        skin->joints.resize(3);
        split.deformation = skin;
        split.vertices.resize(3);
        for (std::uint16_t i = 0; i < 3; ++i) {
            split.vertices[i].joints[0] = i;
            split.vertices[i].weights[0] = 255;
        }
        split.indices = {0, 0, 0, 1, 0, 1, 2, 1, 2};
        const auto groups = splitSkinTriangles(split, {0, 9}, 2);
        require(groups && groups->size() == 2 &&
            groups->front().sourceJoints == std::vector<std::uint16_t>{0, 1} &&
            groups->back().sourceJoints == std::vector<std::uint16_t>{1, 2} &&
            groups->back().sourceFaces == std::vector<std::uint32_t>{2} &&
            !splitSkinTriangles(split, {3, 3}, 1), "skin batch did not retry the full triangle on overflow");
    }
    {
        // 回到中性表情的首帧还有前一帧位移，此后才可以省去形变顶点流。
        auto neutral = *frameA->deformation;
        neutral.pose->morphWeights.at(0) = 0.f;
        const MeshRange range{0, static_cast<std::uint32_t>(neutral.geometry->indices.size())};
        const auto transition = prepareDeformationDraw(context, neutral, range, frameA->deformation.get());
        const auto rest = prepareDeformationDraw(context, neutral, range, &neutral);
        require(transition && transition->morph && transition->hasPreviousPose && transition->batches.at(0).geometry &&
            rest && !rest->morph && rest->hasPreviousPose && !rest->batches.at(0).geometry &&
            rest->batches.at(0).joints == poseA.joints, "morph transition lost history or rebuilt neutral geometry");
    }
    // 放置到远处以后，世界 float32 坐标无法表达 0.75 的相对位移，网格局部调色板仍须保持精度。
    a.getTransform().setLocalPosition({1e8f, 0.f, 0.f});
    const auto distantFrame = extractRenderFrameInput(scene);
    const auto distant = std::find_if(distantFrame.instances.begin(), distantFrame.instances.end(), [&](const auto& draw) {
        return draw.key && draw.key->node == meshNodeA->getId();
    });
    require(distant != distantFrame.instances.end() && distant->deformation && distant->deformation->pose &&
        distant->deformation->pose->joints.at(1)[3].x == -.75f,
        "instance placement changed the mesh-local joint palette");
    a.getTransform().setLocalPosition({10.f, 0.f, 0.f});
    const auto retained = scene.modelPlayback(left)->pose();
    first = scene.modelPlayback(left)->state();
    first.playing = false;
    first.rate = 2.;
    require(scene.setModelPlayback(left, first) && scene.modelPlayback(left)->pose() == retained,
        "pausing resampled the current pose");
    require(scene.advanceModelPlaybacks(.5) == 1 && !scene.modelPlayback(right)->state().playing &&
        scene.modelPlayback(right)->state().sample.first->seconds == 1. &&
        scene.modelPlayback(left)->state().sample.first->seconds == .25,
        "paused instance moved or non-looping playback skipped its last key");
    require(scene.stepModelPlayback(left, .125) && scene.modelPlayback(left)->state().sample.first->seconds == .5 &&
        !scene.modelPlayback(left)->state().playing && retained->nodes[jointIndex].local[3].x == 1.25f,
        "single step, playback speed or retained pose changed incorrectly");

    first = scene.modelPlayback(left)->state();
    first.sample.first->seconds = .875;
    first.rate = 1.;
    first.playing = true;
    const auto beforeSeek = jointA->motionGeneration();
    require(scene.setModelPlayback(left, first) && jointA->motionGeneration() != beforeSeek,
        "seeking did not invalidate old motion");
    const auto beforeWrap = jointA->motionGeneration();
    const auto beforeStep = playbackA->pose();
    const auto preview = playbackA->stepped(.25);
    require(preview && preview->sample.first->seconds == .125 && playbackA->state().sample.first->seconds == .875 &&
        playbackA->pose() == beforeStep && !playbackA->stepped(-1.) &&
        !playbackA->stepped(std::numeric_limits<double>::infinity()), "time preview changed the live playback");
    require(scene.advanceModelPlaybacks(.25) == 1 && scene.modelPlayback(left)->state().sample.first->seconds == .125 &&
        jointA->motionGeneration() != beforeWrap, "looping did not preserve elapsed time and mark the jump");

    // 第二片段独占混合权重，倒放越过零时只回绕第二条时间轴。
    first.rate = -1.;
    first.sample = {ModelClipSample{0, .5}, ModelClipSample{1, .125}, 1.f};
    require(scene.setModelPlayback(left, first), "could not prepare reverse playback");
    const auto reverse = playbackA->stepped(.25);
    const auto beforeReverse = jointA->motionGeneration();
    require(reverse && reverse->sample.first->seconds == .5 && reverse->sample.second->seconds == .875 &&
        scene.stepModelPlayback(left, .25) && playbackA->state().sample.first->seconds == .5 &&
        playbackA->state().sample.second->seconds == .875 && jointA->motionGeneration() != beforeReverse,
        "reverse step disagreed with the time preview");

    first.rate = 1.;
    first.sample = {ModelClipSample{0, .5}, ModelClipSample{1, .5}, .5f};
    first.playing = false;
    require(scene.setModelPlayback(left, first), "could not blend local clips on the instance");
    const auto mixed = scene.modelPlayback(left)->pose();
    require(mixed->nodes[meshIndex].morphWeights.at(0).at(0) == .375f &&
        poseA.morphWeights.at(0) == .25f && poseA.joints.at(1)[3].x == -.75f &&
        jointA->getTransform().getLocalMatrix()[3].x == 1.75f && jointB->getTransform().getLocalMatrix()[3].x == 2.f,
        "clip blend was applied to the wrong pose or instance");
    auto bad = first;
    bad.sample.blend = 2.f;
    require(!scene.setModelPlayback(left, bad) && !scene.stepModelPlayback(left, -.25) &&
        scene.modelPlayback(left)->pose() == mixed && scene.modelPlayback(left)->state().sample.blend == .5f,
        "rejected playback command updated pose or state");

    const auto jointParent = jointA->getParent();
    require(scene.reparent(jointA) && !scene.modelPlayback(jointA->getId()) && !scene.findModelNode(left, jointIndex) &&
        !scene.modelPlaybackRootId(jointA->getId()) &&
        jointA->getTransform().getLocalMatrix()[3].x == 2.f &&
        scene.reparent(jointA, jointParent) && scene.findModelNode(left, jointIndex) == jointA &&
        jointA->getTransform().getLocalMatrix()[3].x == 1.75f, "moved source node kept a stale animated overlay");
    auto detached = scene.detach(&a);
    Scene other("reattached model playback");
    require(detached && !scene.modelPlayback(left) && other.attach(std::move(detached)) &&
        other.modelPlayback(left)->pose() == mixed && other.findModelNode(left, jointIndex) == jointA &&
        jointA->getTransform().getLocalMatrix()[3].x == 1.75f, "moving an entire instance changed its playback state");
    // 挂接后只有新场景能推进该实例，冻结时连姿态快照也应保持。
    first.playing = true;
    require(other.setModelPlayback(left, first), "could not restart moved playback");
    const auto frozen = other.modelPlayback(left)->pose();
    require(scene.advanceModelPlaybacks(.1, right) == 0 && other.advanceModelPlaybacks(.1, left) == 0 &&
        other.modelPlayback(left)->pose() == frozen && other.advanceModelPlaybacks(.1) == 1 &&
        other.modelPlayback(left)->pose() != frozen, "playback index did not follow detached subtree");
    verifyPlaybackBlendEndpoints(scene, right, *jointB);
}

static void verifyInstanceMorphOverride(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    const auto model = assets.loadModelAsset("tests/fixtures/two_joints_morph.gltf");
    Scene scene("instance morph override");
    require(model && scene.attachModel(*model, scene.getInstanceId()) && scene.attachModel(*model, scene.getInstanceId()),
        "could not instantiate the morph slider fixture");
    const auto left = scene.getRootChildren()[0]->getId();
    const auto right = scene.getRootChildren()[1]->getId();
    const auto index = model->animations.at(0).tracks.at(1).node;
    const auto* node = scene.findModelNode(left, index);
    require(node && !node->getMeshes().empty(), "could not find the imported morph target");
    const auto& mesh = *node->getMeshes().front();
    const auto binding = scene.modelMorphAttachment(node->getId(), mesh.slotId());
    require(binding && binding->node == index && binding->attachment == 0, "wrong slider attachment identity");

    ModelPlaybackState sample;
    sample.sample.first = ModelClipSample{0, .5};
    sample.looping = false;
    require(scene.setModelPlayback(left, sample) && scene.setModelPlayback(right, sample), "could not set initial morph keys");
    const ModelMorphKey key{binding->node, binding->attachment, 0};
    const auto weight = [&](SceneNode::Id root) {
        return scene.modelPlayback(root)->pose()->nodes[binding->node].morphWeights[binding->attachment][0];
    };
    require(weight(left) == .5f && weight(right) == .5f, "wrong initial clip weights");
    sample.morphOverrides[key] = -.125f;
    sample.playing = true;
    require(scene.setModelPlayback(left, sample) && weight(left) == -.125f && weight(right) == .5f &&
        scene.modelMeshPose(*node, mesh)->morphWeights[0] == -.125f, "manual morph was not isolated to its instance");
    require(scene.advanceModelPlaybacks(.25) == 1 && weight(left) == -.125f && weight(right) == .5f,
        "advancing the clip replaced the authored slider value");
    const auto previous = scene.modelPlayback(left)->pose();
    auto invalid = scene.modelPlayback(left)->state();
    invalid.morphOverrides[key] = std::numeric_limits<float>::quiet_NaN();
    require(!scene.setModelPlayback(left, invalid) && scene.modelPlayback(left)->pose() == previous,
        "invalid morph input changed the instance pose");
    sample = scene.modelPlayback(left)->state();
    sample.morphOverrides.clear();
    require(scene.setModelPlayback(left, sample) && weight(left) == .75f && weight(right) == .5f,
        "reset did not recover the current sampled clip weight");
}

static void verifyProjectMaterials(FaultInjectingContext& context) {
    const ModelSource source{"tests/fixtures/uv_sampler.gltf"};
    std::string bytes;
    const glm::vec3 red(1, 0, 0);
    MaterialUV uv{1, {-2, .75f}, {.125f, -.5f}, .123456789f};
    {
        AssetManager assets(context, ".");
        auto model = assets.loadModelAsset(source);
        Scene scene("save");
        require(model && scene.attach(Scene::instantiateModel(*model)) && scene.attach(Scene::instantiateModel(*model)),
            "save fixture failed");
        auto nodes = scene.getMeshNodes();
        auto& left = *nodes[0]->getMeshes().front();
        auto& right = *nodes[1]->getMeshes().front();
        auto asset = left.materialAsset;
        ProjectMaterials section;
        require(section.bind(scene, left, "left/0", "paint", *asset->imported) &&
            !section.bind(scene, right, "left/0", "paint", *asset->imported) &&
            !section.bind(scene, right, "right/0", "duplicate", *asset->imported) &&
            section.bind(scene, right, "right/0", "paint", *asset->imported), "binding alias accepted");
        auto embedded = asset->material.diffuseMap;
        auto sampler = embedded->desc().sampler;
        sampler.addressModeV = SamplerAddressMode::MirroredRepeat;
        auto image = assets.loadVariant({assets.textureSource(embedded).value(), true, sampler});
        auto normal = assets.loadTexture2D("resources/textures/wood.png");
        require(image && normal, "project images missing");
        asset->material.roughness = .375f;
        asset->material.emissiveStrength = 21.f;
        asset->material.doubleSided = true;
        asset->material.normalMap = normal;
        require(left.setMaterialOverride("baseColor", red) && left.setMaterialOverride("map.baseColor", image) &&
            left.setMaterialOverride("map.emissive", MaterialTexture{}) && left.setMaterialOverride("uv.baseColor", uv) &&
            left.setMaterialOverride("opacity", asset->material.opacity) && left.setMaterialOverride("emissive", red) &&
            left.setMaterialOverride("shadingModel", ShadingModel::Toon) &&
            left.setMaterialOverride("toon.shadow", glm::vec3(.15f, .2f, .3f)) &&
            left.setMaterialOverride("toon.threshold", .625f) &&
            left.setMaterialOverride("map.toonRamp", normal) &&
            left.setMaterialOverride("map.toonFace", MaterialTexture{}), "override setup failed");
        std::ostringstream out;
        require(section.write(out, scene, assets) && out.str().find("relative") != std::string::npos &&
            out.str().find("external") == std::string::npos, "project did not save portable references");
        bytes = out.str();
    }
    // 新管理器和新场景，按相反顺序绑定。基础值在两次加载间变化，未编辑项应继续继承。
    AssetManager assets(context, ".");
    auto model = assets.loadModelAsset(source);
    Scene scene("open");
    require(model && scene.attach(Scene::instantiateModel(*model)) && scene.attach(Scene::instantiateModel(*model)),
        "open fixture failed");
    auto nodes = scene.getMeshNodes();
    auto& left = *nodes[1]->getMeshes().front();
    auto& right = *nodes[0]->getMeshes().front();
    auto asset = right.materialAsset;
    auto base = *asset->imported;
    base.opacity = .625f;
    ProjectMaterials section;
    EditHistory history;
    require(section.bind(scene, right, "right/0", "paint", base) &&
        section.bind(scene, left, "left/0", "paint", base), "rebind failed");
    auto target = MaterialTarget::capture(scene, right, MaterialScope::Shared).value();
    require(editMaterial(history, scene, target, {{"roughness", .25f}}), "failed to prepare history");
    const auto reject = [&](std::string text) {
        std::istringstream in(text);
        require(!section.restore(in, scene, assets, history) && history.canUndo() && !left.hasMaterialOverrides() &&
            asset->material.roughness == .25f, "invalid document partially applied");
    };
    reject(bytes + "trailing");
    reject(bytes.substr(0, bytes.size() - 4));
    for (const auto& [from, to] : std::vector<std::pair<std::string, std::string>>{
        {"materials 3", "materials 1"}, {"materials 3", "materials 2"}, {"materials 3", "materials 9"}, {"left/0", "other/0"}, {"right/0", "left/0"},
        {"emissiveStrength 21", "emissiveStrength -1"}, {"emissiveStrength 21", "emissiveStrength 2 emissiveStrength 21"},
        {"roughness ", "unknown "}, {"roughness ", "roughness .3 roughness "},
        {"roughness 0.375", "roughness nan"}, {"opacity 1", "opacity 2"},
        {"wood.png", "lost.png"}, {"uv.baseColor 1", "uv.baseColor 2"}}) {
        auto text = bytes;
        text.replace(text.find(from), from.size(), to);
        reject(text);
    }
    std::istringstream validation(bytes);
    require(section.validate(validation, scene, assets) && !left.hasMaterialOverrides() &&
        asset->material.roughness == .25f && history.canUndo(), "validation changed scene or history");
    std::istringstream in(bytes);
    require(section.restore(in, scene, assets, history) && !history.canUndo() && !history.canRedo(),
        "valid material restore failed");
    const auto value = left.resolvedMaterial();
    require(value.diffuseColor == red && right.resolvedMaterial().diffuseColor != red &&
        value.emissiveColor == red && value.emissiveStrength == 21.f &&
        !left.materialInstance->overrides.find("emissiveStrength") &&
        value.roughness == .375f && value.doubleSided && value.shadingModel == ShadingModel::Toon &&
        value.toonShadowColor == glm::vec3(.15f, .2f, .3f) && value.toonThreshold == .625f &&
        bool(value.toonRamp) && value.toonRamp->desc().format == TextureFormat::RGBA8_UNorm &&
        !value.toonFaceMask && left.materialInstance->overrides.find("map.toonFace") &&
        value.opacity == 1.f && right.resolvedMaterial().opacity == .625f && !right.hasMaterialOverrides() &&
        value.baseColorUV == uv && !value.emissiveMap && left.materialInstance->overrides.find("map.emissive") &&
        value.diffuseMap->desc().sampler.wrapV() == SamplerAddressMode::MirroredRepeat &&
        value.normalMap->desc().format == TextureFormat::RGBA8_UNorm, "saved material values lost");
    require(editMaterial(history, scene, target, {{"roughness", .85f}}) &&
        left.resolvedMaterial().roughness == .85f && right.resolvedMaterial().roughness == .85f &&
        history.undo(scene) && left.resolvedMaterial().roughness == .375f, "inheritance broke after open");
    auto removed = scene.detach(nodes[1]);
    std::istringstream stale(bytes);
    require(removed && !section.restore(stale, scene, assets, history) && history.canRedo(),
        "deleted object restored to another slot");
}

static void verifyTextureEditing(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    UploadProbe delayed, deletedUpload;
    auto executor = std::make_unique<ManualModelExecutor>();
    auto& tasks = *executor;
    ModelLoadQueue queue(assets, 12, 1, std::move(executor));
    MaterialTextures textures(assets, queue);
    EditHistory history;
    Scene scene("Texture edits");
    const ModelSource path{"tests/fixtures/uv_sampler.gltf"};
    auto model = assets.loadModelAsset(path);
    require(model && scene.attach(Scene::instantiateModel(*model)) && scene.attach(Scene::instantiateModel(*model)),
        "texture edit fixture failed");
    auto* node = scene.getMeshNodes().at(0);
    auto& mesh = *node->getMeshes().front();
    auto& sibling = *scene.getMeshNodes().at(1)->getMeshes().front();
    const auto local = MaterialTarget::capture(scene, mesh, MaterialScope::Instance).value();
    const auto shared = MaterialTarget::capture(scene, mesh, MaterialScope::Shared).value();
    const auto original = mesh.resolvedMaterial();
    const auto start = [&](const MaterialTarget& target, const char* id, bool orm = false) {
        require(textures.choose(scene, target, id, orm) &&
            textures.select(scene, "resources/textures/wood.png") && !textures.poll(scene, history),
            "image action not submitted");
    };
    const auto finish = [&] {
        tasks.finish(tasks.tasks.size() - 1);
        const bool applied = textures.poll(scene, history);
        require(!textures.busy(), "image action left pending");
        return applied;
    };
    {
        const auto donor = assets.loadModelAsset("tests/fixtures/packed.gltf");
        require(donor && scene.attach(Scene::instantiateModel(*donor)), "material switch fixture unavailable");
        auto* otherNode = scene.getMeshNodes().back();
        const auto a = mesh.effectiveMaterialAsset();
        const auto b = otherNode->getMeshes().front()->effectiveMaterialAsset();
        require(a && b && a != b, "material switch requires distinct assets");
        // 两次轮询之间完成换槽和撤销。目标指针、原图和覆盖状态全部恢复，只有绑定修订号发生变化。
        const auto switchAndUndo = [&] {
            const auto before = mesh.materialBindingRevision();
            require(setMeshMaterial(history, scene, mesh, b) && mesh.effectiveMaterialAsset() == b &&
                mesh.materialBindingRevision() != before, "material switch did not invalidate pending images");
            const auto changed = mesh.materialBindingRevision();
            require(history.undo(scene) && mesh.effectiveMaterialAsset() == a &&
                mesh.materialBindingRevision() != changed && mesh.materialBindingRevision() != before &&
                mesh.resolvedMaterial().diffuseMap == original.diffuseMap && !mesh.hasMaterialOverrides(),
                "undo revived a previous material binding revision");
        };
        const auto scheduled = tasks.tasks.size();
        require(textures.choose(scene, local, "map.baseColor"), "could not open image chooser");
        switchAndUndo();
        require(!textures.select(scene, "resources/textures/wood.png") && !textures.busy() &&
            tasks.tasks.size() == scheduled && !history.canUndo() && history.canRedo(),
            "stale file choice scheduled an image after switching back");

        start(shared, "map.baseColor");
        tasks.finish(tasks.tasks.size() - 1);
        context.nextProbe = &delayed;
        require(!textures.poll(scene, history) && !context.nextProbe && textures.busy() && !delayed.destroyed,
            "could not hold a submitted texture upload");
        switchAndUndo();
        require(!textures.poll(scene, history) && textures.busy() && !delayed.destroyed,
            "material switch retired an unconfirmed upload");
        delayed.complete = true;
        require(!textures.poll(scene, history) && !textures.busy() && delayed.destroyed == 1 && !delayed.claimed &&
            mesh.resolvedMaterial().diffuseMap == original.diffuseMap &&
            sibling.resolvedMaterial().diffuseMap == original.diffuseMap && !mesh.hasMaterialOverrides() &&
            !history.canUndo() && history.canRedo(), "late upload overwrote a restored material or its redo branch");
        {
            Scene target("Material drop");
            ProjectDocument doc(target, assets, "drop");
            require(doc.attachModel(*model) && doc.attachModel(*donor), "material drop setup failed");
            auto* owner = target.getMeshNodes().front();
            auto& destination = *owner->getMeshes().front();
            auto& source = *target.getMeshNodes().back()->getMeshes().front();
            owner->addMesh(std::make_unique<Mesh>(destination));
            auto& neighbor = *owner->getMeshes().back();
            const auto drag = AssetDrag::capture(target, source, AssetKind::Material, &destination).value();
            using Result = AssetDropResult;
            require(owner->swapMeshes(destination.slotId(), neighbor.slotId()) &&
                doc.dropAsset(drag, nullptr).result == Result::WrongKind &&
                doc.dropAsset(drag, &neighbor).result == Result::Expired && !doc.history().canUndo() &&
                doc.dropAsset(drag, &destination).result == Result::Applied &&
                destination.effectiveMaterialAsset() == b && neighbor.effectiveMaterialAsset() == a &&
                doc.history().undo(target) && destination.effectiveMaterialAsset() == a &&
                doc.dropAsset(drag, &destination).result == Result::Expired && doc.history().canRedo(),
                "material drop followed index or stale binding");
            const auto current = AssetDrag::capture(target, source, AssetKind::Material, &destination).value();
            auto detached = target.detach(target.getMeshNodes().back());
            require(detached && doc.dropAsset(current, &destination).result == Result::Expired &&
                doc.history().canRedo(), "deleted material source published");
        }
        {
            Scene pending("Deleted texture destination");
            ProjectDocument doc(pending, assets, "pending");
            const auto id = doc.addModel(*model);
            require(id && doc.addModel(*donor), "cannot prepare deletion during texture request");
            auto& destination = *pending.getMeshNodes().front()->getMeshes().front();
            auto& source = *pending.getMeshNodes().back()->getMeshes().front();
            const auto donorId = pending.getRootChildren().back()->getId();
            auto& commands = doc.history();
            require(setMeshMaterial(commands, pending, destination, source.effectiveMaterialAsset()) &&
                !doc.removeObject(donorId) && commands.undo(pending), "removed last source of a bound material");
            const auto choice = MaterialTarget::capture(pending, destination, MaterialScope::Instance).value();
            const auto revision = destination.materialBindingRevision();
            require(textures.choose(pending, choice, "map.baseColor") &&
                textures.select(pending, "resources/textures/wood.png") && !textures.poll(pending, commands),
                "cannot start late image");
            tasks.finish(tasks.tasks.size() - 1);
            context.nextProbe = &deletedUpload;
            require(!textures.poll(pending, commands) && !context.nextProbe && textures.busy() &&
                !deletedUpload.destroyed, "cannot hold upload for object removal");
            WorkbenchSelection selection;
            selection.choose(pending, {pending.getMeshNodes().front()->getId(), destination.slotId()});
            selection.toggleLock();
            require(doc.removeObject(id), "could not delete pending destination");
            selection.sync(pending);
            require(!selection.primary().node && !selection.locked().node && commands.undo(pending) &&
                pending.findNode(id) && destination.materialBindingRevision() != revision &&
                !textures.poll(pending, commands) && textures.busy() && !deletedUpload.destroyed,
                "deleted target remained selected or retired the upload too early");
            deletedUpload.complete = true;
            require(!textures.poll(pending, commands) && !textures.busy() && deletedUpload.destroyed == 1 &&
                !deletedUpload.claimed && !destination.hasMaterialOverrides() && commands.canRedo(),
                "late image survived delete and undo");
            std::cout << "Late image: delete and undo invalidated the pending target, redo retained\n";
        }
        require(scene.detach(otherNode) != nullptr, "could not detach material switch fixture");
        history.clear();
    }
    // 两槽来源、材质和原图都相同，必须靠目标身份区分。返回和撤销时顺序各变更一次。
    node->addMesh(std::make_unique<Mesh>(mesh));
    auto& copy = *node->getMeshes().back();
    const auto copyId = copy.slotId();
    start(local, "map.baseColor");
    require(node->swapMeshes(mesh.slotId(), copyId) && node->getMeshes().front().get() == &copy &&
        finish() && mesh.hasMaterialOverrides() && !copy.hasMaterialOverrides() &&
        node->swapMeshes(copyId, mesh.slotId()) && history.undo(scene) && !mesh.hasMaterialOverrides() &&
        history.redo(scene) && node->swapMeshes(mesh.slotId(), copyId) && history.undo(scene) &&
        !copy.hasMaterialOverrides() && !mesh.hasMaterialOverrides(), "texture edit followed slot position");
    const auto removedSlot = MaterialTarget::capture(scene, copy, MaterialScope::Instance).value();
    start(removedSlot, "map.normal");
    require(node->removeMesh(copyId) && !node->removeMesh(copyId), "slot removal failed");
    node->addMesh(std::make_unique<Mesh>(mesh));
    const auto addedId = node->getMeshes().back()->slotId();
    require(addedId != copyId && node->swapMeshes(addedId, mesh.slotId()) && !finish() &&
        !removedSlot.resolve(scene) && !mesh.hasMaterialOverrides() && !node->findMesh(addedId)->hasMaterialOverrides() &&
        node->removeMesh(addedId), "late texture edited a replacement slot");
    start(local, "map.baseColor");
    require(finish() && mesh.resolvedMaterial().diffuseMap->desc().format == TextureFormat::RGBA8_SRGB &&
        mesh.resolvedMaterial().diffuseMap != original.diffuseMap && sibling.resolvedMaterial().diffuseMap == original.diffuseMap &&
        history.undo(scene) && !mesh.hasMaterialOverrides(), "sRGB instance image edit leaked");
    start(shared, "map.emissive");
    require(finish() && sibling.resolvedMaterial().emissiveMap == mesh.resolvedMaterial().emissiveMap &&
        sibling.resolvedMaterial().emissiveMap != original.emissiveMap &&
        sibling.resolvedMaterial().emissiveMap->desc().format == TextureFormat::RGBA8_SRGB && history.undo(scene),
        "shared emissive replacement failed");
    start(local, "map.normal");
    require(finish() && mesh.resolvedMaterial().normalMap->desc().format == TextureFormat::RGBA8_UNorm &&
        history.undo(scene), "normal texture used wrong domain");
    start(local, "map.metallicRoughness", true);
    require(finish() && mesh.resolvedMaterial().aoMap == mesh.resolvedMaterial().metallicRoughnessMap &&
        mesh.resolvedMaterial().aoMap->desc().format == TextureFormat::RGBA8_UNorm &&
        history.undo(scene) && !mesh.hasMaterialOverrides(), "ORM was not a single linear edit");
    // 有效值未变，但遮蔽已从继承改成同值显式覆盖。不能只应用 ORM 的另一半。
    start(local, "map.metallicRoughness", true);
    require(editMaterial(history, scene, local, {{"map.occlusion", original.aoMap}}) && !finish() &&
        mesh.resolvedMaterial().metallicRoughnessMap == original.metallicRoughnessMap &&
        history.undo(scene) && !mesh.hasMaterialOverrides(), "stale ORM overwrote newer intent");
    require(textures.choose(scene, local, "map.baseColor") &&
        textures.select(scene, "tests/fixtures/missing.png") && !finish() && !history.canUndo(),
        "failure changed material history");
    start(local, "map.normal");
    auto newer = assets.reimportModelAsset(path);
    require(newer && scene.refreshModel(*newer) == 2 && !finish() && !mesh.hasMaterialOverrides(),
        "late image crossed asset versions");
    const auto replacement = MaterialTarget::capture(scene, mesh, MaterialScope::Instance).value();
    start(replacement, "map.baseColor");
    {
        Scene replacementScene("Later project");
        EditHistory nextHistory;
        require(replacementScene.attach(Scene::instantiateModel(*newer)), "project switch fixture missing");
        tasks.finish(tasks.tasks.size() - 1);
        require(!textures.poll(replacementScene, nextHistory) && !textures.busy() && !nextHistory.canUndo() &&
            !replacementScene.getMeshNodes().front()->getMeshes().front()->hasMaterialOverrides() &&
            !mesh.hasMaterialOverrides(), "late image crossed projects");
    }
    start(replacement, "map.baseColor");
    auto returning = scene.detach(node);
    require(returning && scene.attach(std::move(returning)) && !finish() && !history.canUndo() &&
        !mesh.hasMaterialOverrides(), "late image crossed subtree detach and reattach");
    start(replacement, "map.baseColor");
    auto removed = scene.detach(node);
    require(removed && !finish() && !history.canUndo() && !sibling.hasMaterialOverrides(),
        "late image crossed scene slots");
}

static void verifyTextureRequests(FaultInjectingContext& context) {
    // 用相同的绝对路径作为内存图名字，两种载入顺序均应读到独立像素和来源。
    for (bool fileFirst : {false, true}) {
        AssetManager cache(context, ".");
        const auto path = cache.resolvePath("logs/material-regression/origin.ppm");
        std::filesystem::create_directories(std::filesystem::path(path).parent_path());
        std::ofstream(path, std::ios::binary) << "P6\n1 1\n255\nabc";
        const unsigned char data[] = "P6\n1 1\n255\nxyz";
        auto file = fileFirst ? cache.loadTexture2D(path) : nullptr;
        auto memory = cache.loadEmbeddedTexture2D(path, data, sizeof(data) - 1);
        if (!fileFirst) file = cache.loadTexture2D(path);
        require(file && memory && file != memory && cache.textureSource(file).value().path == path &&
            !cache.textureSource(memory) && memory == cache.loadEmbeddedTexture2D(path, data, sizeof(data) - 1),
            "memory source collided with a file");
        const auto red = [&](const auto& texture) {
            context.bindTexture2D(0, texture.get());
            unsigned char pixel[4] = {};
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            return pixel[0];
        };
        require(red(file) == 'a' && red(memory) == 'x', "file and memory pixels mixed");
    }
    AssetManager assets(context, ".");
    auto executor = std::make_unique<ManualModelExecutor>();
    auto& tasks = *executor;
    ModelLoadQueue queue(assets, 8, 1, std::move(executor));
    TextureVariant variant{{"resources/textures/wood.png"}, true};
    variant.sampler.addressMode = SamplerAddressMode::ClampToBorder;
    require(!queue.requestTexture(variant) && tasks.tasks.empty(), "accepted unsupported sampler");
    variant.sampler.addressMode = SamplerAddressMode::Repeat;
    const auto first = queue.requestTexture(variant).value();
    require(!queue.requestTexture(variant) && !queue.pollTexture() && !queue.cancelTexture(first + 1),
        "texture request lost exclusivity");
    require(queue.cancelTexture(first) && queue.pollTexture().value().status == ModelStatus::Cancelled,
        "CPU cancellation lost");
    tasks.finish(0);
    require(!queue.pollTexture(), "late CPU result delivered twice");
    for (int mode = 0; mode < 3; ++mode) {
        const auto ticket = queue.requestTexture(variant).value();
        tasks.finish(tasks.tasks.size() - 1);
        UploadProbe probe;
        probe.failQuery = mode == 1;
        context.nextProbe = &probe;
        require(!queue.pollTexture() && !probe.destroyed, "pending upload released early");
        if (!mode) require(queue.cancelTexture(ticket), "cannot cancel device upload");
        require(!queue.pollTexture() && !probe.destroyed, "unconfirmed upload retired");
        probe.complete = true;
        const auto event = queue.pollTexture().value();
        const auto expected = !mode ? ModelStatus::Cancelled : mode == 1 ? ModelStatus::Failed : ModelStatus::Ready;
        require(event.ticket == ticket && event.status == expected && bool(event.texture) == (mode == 2) &&
            bool(event.error) == (mode == 1) && probe.destroyed == 1 && probe.claimed == (mode == 2) &&
            !queue.pollTexture(), "wrong transfer outcome or ownership");
        if (event.texture) {
            variant.source = assets.textureSource(event.texture).value();
            require(variant.source.digest && variant.source.embedded.empty() &&
                assets.loadVariant(variant) == event.texture, "missing image origin or duplicate variant");
        }
    }
    auto changed = variant;
    changed.source.digest = *variant.source.digest ^ 1;
    require(!assets.loadVariant(changed) && queue.requestTexture(changed), "wrong digest handling");
    tasks.finish(tasks.tasks.size() - 1);
    require(queue.pollTexture().value().status == ModelStatus::Failed, "wrong image revision loaded");
    variant.srgb = false;
    require(queue.requestTexture(variant).has_value(), "could not schedule linear variant");
    tasks.finish(tasks.tasks.size() - 1);
    context.slowFailure = true;
    require(queue.pollTexture().value().status == ModelStatus::Failed, "failed GPU upload accepted");
    require(queue.requestTexture(variant).has_value(), "could not retry texture");
    tasks.finish(tasks.tasks.size() - 1);
    UploadProbe closing;
    context.nextProbe = &closing;
    require(!queue.pollTexture(), "closing fixture unexpectedly ready");
    queue.close();
    require(queue.pollTexture().value().status == ModelStatus::Cancelled && closing.destroyed == 1 &&
        !closing.claimed && !queue.pollTexture() && !queue.requestTexture(variant), "texture shutdown leaked");
}

static void checkMaterialPreview(AssetManager& assets) {
    Scene scene("Material gestures");
    const auto asset = std::make_shared<MaterialAsset>();
    const glm::vec3 white(1), red(1, 0, 0), green(0, 1, 0);
    asset->material.diffuseColor = white;
    const auto add = [&](const char* name) {
        auto node = std::make_unique<SceneNode>(name);
        auto mesh = std::make_unique<Mesh>();
        mesh->materialAsset = asset;
        auto* result = mesh.get();
        node->addMesh(std::move(mesh));
        require(scene.attach(std::move(node)), "cannot attach color target");
        return result;
    };
    auto* a = add("A");
    auto* b = add("B");
    ProjectDocument document(scene, assets, "color");
    const auto first = *MaterialTarget::capture(scene, *a, MaterialScope::Instance);
    const auto second = *MaterialTarget::capture(scene, *b, MaterialScope::Instance);
    const auto shared = *MaterialTarget::capture(scene, *a, MaterialScope::Shared);
    auto& preview = document.materialPreview();
    auto& history = document.history();
    const auto clean = [&] {
        return !a->hasMaterialOverrides() && !b->hasMaterialOverrides() && !history.canUndo() && history.canRedo() &&
            asset->material.diffuseColor == white && !document.hasUnsavedChanges();
    };
    require(preview.update({first, second}, "baseColor", red) && !history.canUndo() &&
        preview.update({first, second}, "baseColor", green) && preview.finish(true) && history.undo(scene) && clean(),
        "color preview was not one command");
    require(preview.update({first}, "baseColor", red) && history.canRedo() &&
        preview.update({first}, "baseColor", white) && preview.finish(true) && clean(), "no-op created a local override");
    require(preview.update({shared}, "baseColor", red) && b->resolvedMaterial().diffuseColor == red &&
        preview.finish(false) && clean(), "shared cancel left color or truncated redo");
    require(!preview.update({first, first}, "baseColor", red) && !preview.update({shared, second}, "baseColor", red) &&
        !preview.update({first, second}, "baseColor", glm::vec3(-1)) && clean(), "invalid color batch published");
    require(preview.update({first, second}, "baseColor", red) && !preview.update({first}, "baseColor", green) &&
        clean(), "changed batch membership leaked a preview");
    require(a->setMaterialOverride("baseColor", green) && preview.update({first, second}, "baseColor", red) &&
        preview.update({first, second}, "baseColor", white) && preview.finish(true) &&
        a->resolvedMaterial().diffuseColor == green && !b->hasMaterialOverrides() && history.canRedo() &&
        !document.hasUnsavedChanges(), "return to primary color flattened mixed values");
    a->resetMaterialInstance();
    require(preview.update({first, second}, "baseColor", red), "hidden member setup failed");
    scene.findNode(first.nodeId())->setVisible(false);
    require(!preview.finish(true) && clean(), "hidden member accepted batch");
    scene.findNode(first.nodeId())->setVisible(true);
    {
        ProjectDocument closing(scene, assets, "closing");
        require(closing.materialPreview().update({shared}, "baseColor", red), "closing setup failed");
    }
    require(clean(), "closing document left a shared preview");
    // 模拟外部通过可写引用修改。取消只移除预览字段，提交也不能抢占冲突值。
    const auto unchangedHistory = [&] {
        return !history.canUndo() && history.canRedo() && history.atSavePoint() && !document.hasUnsavedChanges();
    };
    require(preview.update({first, second}, "baseColor", red) &&
        b->ensureMaterialInstance().overrides.set("roughness", .37f), "external roughness setup failed");
    const bool cancelled = preview.finish(false);
    const bool keptRoughness = !a->hasMaterialOverrides() && b->materialInstance && b->resolvedMaterial().roughness == .37f &&
        !b->materialInstance->overrides.find("baseColor") && unchangedHistory();
    b->resetMaterialInstance();
    require(preview.update({first, second}, "baseColor", red) &&
        b->ensureMaterialInstance().overrides.set("baseColor", green), "conflicting color setup failed");
    const bool committed = preview.finish(true);
    const bool keptColor = !a->hasMaterialOverrides() && b->resolvedMaterial().diffuseColor == green && unchangedHistory();
    a->resetMaterialInstance();
    b->resetMaterialInstance();
    require(preview.update({first, second}, "baseColor", red), "same-instance rebind setup failed");
    b->publishMaterialBinding(asset, b->materialInstance);
    const bool rebound = preview.finish(true);
    std::cout << "External edits: cancelled=" << cancelled << " keptRoughness=" << keptRoughness
        << " committed=" << committed << " keptColor=" << keptColor << " rebound=" << rebound
        << " leftover=" << b->hasMaterialOverrides() << '\n';
    require(cancelled && keptRoughness && !committed && keptColor && !rebound && clean(), "preview rollback lost external edits");
    require(preview.update({first, second}, "baseColor", red), "replacement setup failed");
    auto replacement = std::make_shared<MaterialInstance>(asset);
    require(replacement->overrides.set("baseColor", red), "replacement color setup failed");
    b->publishMaterialBinding(asset, replacement);
    require(!preview.finish(true) && !a->hasMaterialOverrides() && b->materialInstance == replacement &&
        b->resolvedMaterial().diffuseColor == red && unchangedHistory(), "replacement mistaken for preview");
    b->resetMaterialInstance();
    require(preview.update({first, second}, "baseColor", red), "stale slot setup failed");
    b->publishMaterialBinding(std::make_shared<MaterialAsset>(), {});
    require(!preview.finish(true) && clean(), "stale slot did not roll back the rest");
    require(preview.update({shared}, "baseColor", green), "shared setup failed");
    auto detached = scene.detach(scene.findNode(first.nodeId()));
    require(detached && !preview.finish(true) && clean(), "orphaned shared preview changed the asset");
    std::cout << "Color preview: shared and local cancel, no-op, stale slot and orphan rollback preserved redo\n";
}

static void checkTransformHistory(AssetManager& assets) {
    Scene scene("Transform history");
    const auto add = [&](const char* name, SceneNode* parent = nullptr) {
        auto node = std::make_unique<SceneNode>(name);
        auto* result = node.get();
        require(scene.attach(std::move(node), parent), "could not attach transform fixture");
        return result;
    };
    auto* group = add("Group");
    auto* child = add("Child", group);
    auto* lamp = add("Lamp");
    auto* mist = add("Mist");
    lamp->setLight(SceneLight{});
    mist->setFogMedium(FogMedium{});
    group->getTransform().setLocalPosition({4, 2, 0});
    group->getTransform().setLocalRotation({0, 0, 90});
    child->getTransform().SetSourceLocalMatrix(glm::translate(glm::mat4(1), glm::vec3(2, 0, 0)));
    ProjectDocument document(scene, assets, "transform");
    auto& edits = document.transforms();
    auto& history = document.history();
    const auto pos = [&](SceneNode* node) {
        scene.updateWorldTransforms();
        return glm::vec3(node->getTransform().worldMatrix()[3]);
    };
    const auto close = [](glm::vec3 a, glm::vec3 b) { return glm::distance(a, b) < .0001f; };
    const auto a = group->getId(), b = child->getId(), c = lamp->getId(), d = mist->getId();
    const auto x = glm::vec3(1, 0, 0), y = glm::vec3(0, 1, 0), z = glm::vec3(0, 0, 1);
    const auto origin = pos(child);
    const auto basis = transformAxes(*child, TransformAxisSpace::Local);
    require(close(origin, {4, 4, 0}) && basis && close((*basis)[0], y), "parent or source matrix lost");
    const auto translate = [&](glm::vec3 axis, float amount, bool snap = false) {
        return edits.preview({TransformTool::Translate, {}, axis, amount, snap});
    };
    const auto path = std::filesystem::path("logs/material-regression/ordinary.renderproj");
    require(edits.begin({{a}, {b}, {c}, {d}}), "mixed gesture refused");
    for (int i = 1; i <= 40; ++i)
        require(translate(x, .019f * i, true) && !history.canUndo(), "preview became a command");
    require(close(pos(child), origin + .75f * x) && close(pos(lamp), .75f * x) && close(pos(mist), .75f * x) &&
        child->getTransform().localPosition() == glm::vec3(0) && !document.save(path) &&
        edits.finish(true) && document.hasUnstoredSceneEdits() && document.save(path) && history.atSavePoint(),
        "parent applied twice or ordinary save failed");
    require(history.undo(scene) && document.hasUnsavedChanges() && close(pos(child), origin) && !history.canUndo(),
        "mixed undo did not restore the child or dirty state");
    require(history.redo(scene) && !document.hasUnsavedChanges() && close(pos(child), origin + .75f * x),
        "mixed redo did not restore the saved transform");
    require(history.undo(scene), "could not undo the saved transform a second time");
    if (!document.save(path)) throw std::runtime_error("save after mixed undo: " + document.status());
    require(history.canRedo(), "saving the undone transform truncated redo");
    require(edits.begin({{b}}) && translate((*basis)[0], 1.f) && close(pos(child), origin + y) &&
        edits.finish(false) && close(pos(child), origin) && history.canRedo(), "local drag did not cancel");
    require(edits.begin({{b}}) && translate(x, 0.f) && edits.finish(true) && history.atSavePoint() && history.canRedo(),
        "zero change truncated redo");
    for (bool hide : {false, true}) {
        require(edits.begin({{c}, {b}}) && translate(x, 2.f), "final validation preview failed");
        if (hide) group->setVisible(false);
        else group->getTransform().setLocalScale({0, 1, 1});
        const bool committed = edits.finish(true);
        std::cout << "Parent " << (hide ? "hidden" : "singular") << " at finish: committed=" << committed << '\n';
        require(!committed && !document.hasUnsavedChanges() && history.canRedo() &&
            pos(lamp) == glm::vec3(0) && child->getTransform().localPosition() == glm::vec3(0) &&
            (hide ? !group->isVisibleSelf() : group->getTransform().localScale().x == 0.f),
            "finish used an invalid parent or overwrote an external edit");
        group->setVisible(true);
        group->getTransform().setLocalScale({1, 1, 1});
    }
    const auto light = LightingState::capture(*lamp);
    require(edits.begin({{c}, {b}}) && translate(x, 2.f), "interlock preview failed");
    auto temporary = LightingState::capture(*lamp);
    auto brighter = temporary;
    brighter.light->intensity += 1.f;
    const bool removed = document.lighting().remove(c);
    std::cout << "Remove light during preview=" << removed << '\n';
    require(!removed && !document.lighting().add(light) && !document.lighting().preview(c, brighter) &&
        !document.lighting().edit(c, temporary, brighter) && !history.redo(scene) &&
        edits.finish(false) && !history.canUndo() && history.canRedo() && !document.hasUnsavedChanges() &&
        pos(lamp) == glm::vec3(0) && close(pos(child), origin), "lighting command captured temporary values");
    require(document.lighting().remove(c) && !scene.findNode(c) && history.undo(scene) &&
        scene.findNode(c) == lamp && pos(lamp) == glm::vec3(0) && history.atSavePoint(), "normal light undo failed");
    require(document.lighting().preview(c, brighter) && !edits.begin({{b}}) && !history.redo(scene) &&
        document.lighting().finishPreview(false) && history.canRedo() && pos(lamp) == glm::vec3(0),
        "lighting preview allowed overlapping edits");
    require(edits.begin({{c}, {b}}) && translate(x, 2.f), "hidden test preview failed");
    child->setVisible(false);
    require(!translate(x, 3.f) && !child->isVisibleSelf() && close(pos(child), origin) &&
        pos(lamp) == glm::vec3(0) && history.canRedo(), "external visibility edit was lost or preview leaked");
    child->setVisible(true);
    group->getTransform().setLocalScale({2, 1, 1});
    require(edits.begin({{c}, {b}}) && translate(y, .25f) &&
        !edits.preview({TransformTool::Rotate, {}, z, 45, false}) && !edits.active() &&
        pos(lamp) == glm::vec3(0) && child->getTransform().localPosition() == glm::vec3(0) &&
        !document.hasUnsavedChanges() && history.canRedo(), "shear left a partial edit");
    group->getTransform().setLocalScale({0, 1, 1});
    require(edits.begin({{c}, {b}}) && !translate(x, 1) && pos(lamp) == glm::vec3(0) && history.canRedo(),
        "singular parent allowed a partial edit");
    group->getTransform().setLocalScale({1, 1, 1});
    require(edits.begin({{c}, {b}}) && translate(x, 2) && scene.reparent(child, nullptr) &&
        !edits.finish(true) && pos(lamp) == glm::vec3(0) && child->getTransform().localPosition() == glm::vec3(0) &&
        history.canRedo() && scene.reparent(child, group), "stale target left a partial edit");
    // 绕自身世界原点旋转，导入偏移不可改变轴心；随后按世界 X 放大，验证角度和倍率吸附。
    require(edits.begin({{b}}) && edits.preview({TransformTool::Rotate, origin, z, 83.f, true}) &&
        edits.finish(true) && close(pos(child), origin) && close(child->getTransform().localRotation(), 90.f * z) &&
        history.undo(scene), "snapped world rotation lost pivot");
    require(edits.begin({{b}}) && edits.preview({TransformTool::Scale, origin, x, 1.24f, true}) &&
        edits.finish(true) && close(pos(child), origin) && close(child->getTransform().localScale(), {1, 1.2f, 1}) &&
        history.undo(scene), "world scale did not map into the rotated parent");
    require(edits.begin({{c}, {d}}) && translate(x, 1.f) && edits.finish(true) &&
        !document.hasUnstoredSceneEdits() && document.save(path) && history.undo(scene) && history.redo(scene) &&
        !document.hasUnsavedChanges(), "managed lights/fog cannot be saved");
    std::cout << "Transforms: 40 updates, mixed parent+child+lamp+mist x=0.75 once, shear/singular/stale rolled back, light/fog saved\n";
}

static void checkModelImportRetry(FaultInjectingContext& context, AssetManager& assets) {
    struct Files {
        std::string base = "retry-model-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        std::string root = "logs/material-regression/" + base;
        ~Files() {
            for (auto ext : {".obj", ".mtl", ".ppm", ".gltf"}) std::remove((root + ext).c_str());
        }

        void write(bool replacement) const {
            std::ofstream image(root + ".ppm", std::ios::binary);
            const char pixel[] = {static_cast<char>(replacement ? 0 : 255),
                static_cast<char>(replacement ? 255 : 0), 0};
            image << "P6\n1 1\n255\n";
            image.write(pixel, sizeof(pixel));
            std::ofstream materials(root + ".mtl");
            materials << "newmtl A\nKd 1 1 1\nmap_Kd " << base << ".ppm\nnewmtl B\nKd 0 0 1\n";
            std::ofstream model(root + ".obj");
            model << "mtllib " << base << ".mtl\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n";
            model << "o First\nusemtl A\nf " << (replacement ? "1 2 3 4" : "1 2 3") << "\n";
            model << "o Second\nusemtl B\nf " << (replacement ? "1 2 3 4" : "1 3 4") << "\n";
            require(image.good() && materials.good() && model.good(), "could not write model retry fixture");
        }
    } files;

    files.write(false);
    const auto before = assets.getMeshResourceStats();
    context.geometryUploadsBeforeFailure = 1;
    require(!assets.loadModelAsset(files.root + ".obj") &&
        assets.getMeshResourceStats().uploadCount == before.uploadCount, "partial model was published");

    files.write(true);
    auto model = assets.loadModelAsset(files.root + ".obj");
    require(model && model->meshes.size() == 2, "replacement model could not be imported");
    const Texture2D* texture = nullptr;
    for (const auto& mesh : model->meshes) {
        require(mesh->resource && mesh->resource->indexCount() == 6, "model retry reused stale geometry");
        if (mesh->material && mesh->material->material.diffuseMap) texture = mesh->material->material.diffuseMap.get();
    }
    require(texture != nullptr, "replacement model diffuse texture missing");
    context.bindTexture2D(0, texture);
    unsigned char pixel[4] = {};
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    require(pixel[0] == 0 && pixel[1] == 255, "model retry reused stale decoded pixels");

    // 只改贴图，保持长度和时间戳相同。显式重导入必须读取新字节，旧引用仍然可读。
    const auto path = files.root + ".ppm";
    const auto replaceImageOnly = [&] {
        const auto stamp = std::filesystem::last_write_time(path);
        {
            std::ofstream image(path, std::ios::binary);
            const char blue[] = {0, 0, static_cast<char>(255)};
            image << "P6\n1 1\n255\n";
            image.write(blue, sizeof(blue));
        }
        std::filesystem::last_write_time(path, stamp);
    };
    replaceImageOnly();
    auto updated = assets.reimportModelAsset(ModelSource{files.root + ".obj"});
    require(updated && updated->version.content != model->version.content, "texture-only reload missed new bytes");
    auto blue = assets.loadTexture2D(path, true);
    require(blue && blue.get() != texture, "reload reused stale cached texture");
    context.bindTexture2D(0, blue.get());
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    require(pixel[2] == 255 && pixel[1] == 0, "reloaded texture had stale bytes");
    context.bindTexture2D(0, texture);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    require(pixel[1] == 255 && pixel[2] == 0, "reload modified an existing instance");
    const ModelSource outer{files.root + ".obj"};
    const ModelSource inner{outer.path, {}, {false}};
    const auto diffuse = [](const ModelAsset& candidate) {
        for (const auto& material : candidate.materials)
            if (material->material.diffuseMap) return material->material.diffuseMap;
        return std::shared_ptr<Texture2D>{};
    };
    {
        // 同一外部图从默认采样切到最近邻。新查询必须看到新字节，旧实例仍持有红图。
        AssetManager variants(context, ".");
        const ModelSource gltf{files.root + ".gltf"};
        const auto writeModel = [&](bool nearest) {
            std::ifstream input("tests/fixtures/red.gltf");
            std::string text((std::istreambuf_iterator<char>(input)), {});
            const auto uri = text.find("data:image");
            text.replace(uri, text.find('"', uri) - uri, files.base + ".ppm");
            if (nearest) {
                text.insert(text.find("\"source\": 0"), "\"sampler\": 0, ");
                text.insert(text.find("\"textures\""), R"("samplers":[{"magFilter":9728,"minFilter":9728}],)");
            }
            std::ofstream(gltf.path) << text;
        };
        files.write(false);
        writeModel(false);
        auto original = variants.loadModelAsset(gltf);
        require(original && diffuse(*original) && diffuse(*original) == variants.loadTexture2D(path, true),
            "default sampler fixture failed");
        auto linearRed = variants.loadTexture2D(path, false);
        replaceImageOnly();
        writeModel(true);
        auto nearest = variants.reimportModelAsset(gltf);
        auto defaultBlue = variants.loadTexture2D(path, true);
        auto linearBlue = variants.loadTexture2D(path, false);
        require(nearest && diffuse(*nearest) && diffuse(*nearest)->desc().sampler.magFilter == TexelFilter::Nearest &&
            defaultBlue && defaultBlue != diffuse(*nearest) && defaultBlue != diffuse(*original) &&
            linearBlue && linearBlue != linearRed, "old image survived sampler change");
        context.bindTexture2D(0, linearBlue.get());
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        require(pixel[2] == 255 && !pixel[0], "linear sampler did not acquire blue");
        context.bindTexture2D(0, defaultBlue.get());
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        require(pixel[2] == 255 && !pixel[0], "default sampler did not acquire blue");
        context.bindTexture2D(0, diffuse(*original).get());
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        require(pixel[0] == 255 && !pixel[2], "old red material changed");
        files.write(false);
        std::shared_ptr<ModelAsset> green;
        context.afterGeometry = [&] {
            files.write(true);
            green = variants.reimportModelAsset(gltf);
        };
        require(!variants.reimportModelAsset(outer) && green && diffuse(*green),
            "late default sampler overwrote newer nearest upload");
    }
    // 外层已上传红图，内层以另一组选项发布绿图。红图必须随失败候选释放。
    files.write(false);
    std::shared_ptr<ModelAsset> newer;
    context.afterGeometry = [&] {
        files.write(true);
        newer = assets.reimportModelAsset(inner);
    };
    require(!assets.reimportModelAsset(outer) && newer && assets.loadModelAsset(outer) == updated &&
        diffuse(*updated) == blue && diffuse(*newer) == assets.loadTexture2D(path, true) && diffuse(*newer) != blue,
        "older model overwrote shared texture");
    files.write(false);
    context.afterGeometry = [&] { newer = assets.reimportModelAsset(inner); };
    auto same = assets.reimportModelAsset(outer);
    require(same && newer && diffuse(*same) == diffuse(*newer) && diffuse(*same) == assets.loadTexture2D(path, true),
        "equivalent uploads published different textures");
    {
        AssetManager trimmed(context, ".");
        files.write(false);
        bool innerPublished = false;
        context.afterGeometry = [&] {
            files.write(true);
            innerPublished = bool(trimmed.reimportModelAsset(inner));
            trimmed.releaseUnusedModels();
        };
        require(!trimmed.reimportModelAsset(outer) && innerPublished && trimmed.loadTexture2D(path, true),
            "cache trim removed the newer image revision");
    }
    {
        AssetManager refreshed(context, ".");
        files.write(false);
        const auto original = refreshed.loadModelAsset(outer);
        replaceImageOnly();
        ModelLoadQueue queue(refreshed, 1);
        require(queue.request(outer, 1, ModelLoadMode::ReuseMatching).has_value(), "reload rejected");
        std::optional<ModelCompletion> event;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!(event = queue.poll()) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        require(original && event && event->model && event->model->version.content != original->version.content &&
            diffuse(*event->model) != diffuse(*original), "ordinary load ignored changed dependency");
    }
    {
        AssetManager edited(context, ".");
        files.write(false);
        Scene scene("Edited source");
        auto original = edited.loadModelAsset(outer);
        require(original && diffuse(*original) && scene.attach(Scene::instantiateModel(*original)),
            "editable model unavailable");
        std::weak_ptr<ModelAsset> live = original;
        for (const auto& asset : original->materials) {
            if (!asset->material.diffuseMap) continue;
            asset->material.diffuseMap.reset();
            asset->material.roughness = .125f;
        }
        original.reset();
        edited.releaseUnusedModels();
        require(!live.expired() && edited.loadModelAsset(outer) == live.lock(), "trim split a live model version");
        auto manual = std::make_unique<ManualModelExecutor>();
        auto& tasks = *manual;
        ModelLoadQueue queue(edited, 1, 1, std::move(manual));
        const UploadBudget whole{1024 * 1024, 10000.0};
        require(queue.request(outer, 1, ModelLoadMode::ReuseMatching).has_value(), "ordinary reuse rejected");
        tasks.finish(0);
        const auto reused = queue.poll(whole).value().model;
        require(reused && reused == live.lock() && !diffuse(*reused) && queue.lastFrame().submittedCount == 0,
            "edited shared texture triggered an unintended reload");
        for (const auto& asset : reused->materials)
            if (asset->imported->diffuseMap)
                require(asset->material.roughness == .125f, "ordinary reuse lost shared roughness");
        require(queue.request(outer, 2, ModelLoadMode::Reimport).has_value(), "explicit reload rejected");
        tasks.finish(1);
        const auto reloaded = queue.poll(whole).value().model;
        require(reloaded && reloaded != reused && diffuse(*reloaded) && !diffuse(*reused),
            "explicit reload lost the source texture or mutated a live instance");
    }
    // 两个导入选项共享图片，调换请求顺序验证命中缓存也受修订号保护。
    for (bool reuseFirst : {true, false}) {
        AssetManager shared(context, ".");
        files.write(false);
        auto original = shared.loadModelAsset(outer);
        require(original && diffuse(*original), "shared dependency fixture failed");
        auto controlled = std::make_unique<ManualModelExecutor>();
        auto& tasks = *controlled;
        ModelLoadQueue queue(shared, 1, 1, std::move(controlled));
        const UploadBudget whole{1024 * 1024, 10000.0};
        if (reuseFirst) {
            require(queue.request(outer, 1, ModelLoadMode::ReuseMatching).has_value(), "reuse rejected");
            tasks.finish(0);
            replaceImageOnly();
            auto newerModel = shared.reimportModelAsset(inner);
            require(newerModel && queue.poll(whole).value().status == ModelStatus::Failed &&
                shared.loadTexture2D(path, true) == diffuse(*newerModel) && diffuse(*original) != diffuse(*newerModel),
                "late cache hit ignored a newer shared image");
        } else {
            replaceImageOnly();
            auto olderExecutor = std::make_unique<ManualModelExecutor>();
            auto& olderTasks = *olderExecutor;
            ModelLoadQueue conflict(shared, 1, 1, std::move(olderExecutor));
            require(conflict.request(inner, 2).has_value(), "conflicting request rejected");
            olderTasks.finish(0);
            files.write(false);
            require(queue.request(outer, 3, ModelLoadMode::ReuseMatching).has_value(), "newer reuse rejected");
            tasks.finish(0);
            require(queue.poll(whole).value().model == original && queue.lastFrame().submittedCount == 0 &&
                conflict.poll(whole).value().status == ModelStatus::Failed &&
                shared.loadTexture2D(path, true) == diffuse(*original), "cache hit failed to protect shared image");
        }
    }
    for (bool change : {false, true}) {
        AssetManager independent(context, ".");
        files.write(false);
        context.afterTexture = [&] {
            if (change) files.write(true);
            newer = independent.loadModelAsset(inner);
        };
        const auto direct = independent.loadTexture2D(path, true);
        require(newer && diffuse(*newer) && independent.loadTexture2D(path, true) == diffuse(*newer) &&
            (change ? !direct : direct == diffuse(*newer)), "standalone upload returned a superseded dependency");
    }
}

static void verifyTexturePriority(FaultInjectingContext& context) {
    // 同一个 glTF 提供两种工作流。随库 Assimp 将首选图与备用图分别放在 DIFFUSE 的 1、0 槽。
    const std::string folder = "logs/material-regression/texture-priority/";
    std::filesystem::create_directories(folder);
    std::ifstream input("tests/fixtures/red.gltf");
    std::string json((std::istreambuf_iterator<char>(input)), {});
    const auto first = json.find(R"("images":)");
    const auto last = json.find(R"("meshes":)");
    require(first < last && last != std::string::npos, "bad priority fixture template");
    json.replace(first, last - first, R"(
        "extensionsUsed":["KHR_materials_pbrSpecularGlossiness","KHR_texture_transform"],
        "images":[{"uri":"primary.ppm"},{"uri":"second.ppm"}],
        "textures":[{"source":0},{"source":1}],
        "materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0,
          "extensions":{"KHR_texture_transform":{"offset":[0.5,0]}}}},
          "extensions":{"KHR_materials_pbrSpecularGlossiness":{"diffuseTexture":{"index":1}}}}],
    )");
    const auto path = folder + "priority.gltf";
    std::ofstream(path) << json;
    std::ofstream(folder + "primary.ppm", std::ios::binary) << "P6\n1 1\n255\nabc";
    std::ofstream(folder + "second.ppm", std::ios::binary) << "P6\n1 1\n255\ndef";
    for (bool missing : {false, true}) {
        if (missing) std::filesystem::remove(folder + "primary.ppm");
        AssetManager assets(context, ".");
        context.textureUploadsBeforeFailure = 1;
        const auto loaded = assets.loadModelAsset(path);
        require(loaded && context.textureUploadsBeforeFailure == 0, "unused backup texture was uploaded");
        context.textureUploadsBeforeFailure = -1;
        const auto& map = loaded->meshes.at(0)->material->material.diffuseMap;
        require(loaded->meshes.at(0)->material->material.baseColorUV.offset.x == (missing ? 0.f : .5f),
            "backup texture inherited the primary transform");
        require(map && map == assets.loadTexture2D(folder + (missing ? "second.ppm" : "primary.ppm"), true),
            "wrong diffuse source selected");
    }
}

static void verifyModelPublication(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    const ModelSource packed{"tests/fixtures/packed.gltf"};
    testing::failNextStbAllocation();
    require(!assets.loadModelAsset(packed), "transient decode failure published a model");
    context.textureUploadsBeforeFailure = 1;
    require(!assets.loadModelAsset(packed) && context.textureUploadsBeforeFailure == -1,
        "second texture upload failure published a model");
    // 若失败的第一张图已泄漏到缓存，重试只会上传一张，第二次注入不会触发。
    context.textureUploadsBeforeFailure = 1;
    require(!assets.loadModelAsset(packed) && context.textureUploadsBeforeFailure == -1,
        "failed candidate polluted the texture cache");
    auto first = assets.loadModelAsset(packed);
    require(first && assets.loadModelAsset(packed) == first, "successful model not cached");
    const auto uploads = assets.getMeshResourceStats().uploadCount;
    context.geometryUploadsBeforeFailure = 0;
    require(!assets.reimportModelAsset(packed) && assets.loadModelAsset(packed) == first,
        "failed geometry replaced a good model");
    context.afterGeometry = [&] { assets.cancelModelImport(packed); };
    require(!assets.reimportModelAsset(packed) && assets.loadModelAsset(packed) == first &&
        uploads == assets.getMeshResourceStats().uploadCount, "cancelled candidate was published");
    std::shared_ptr<ModelAsset> newest;
    context.afterGeometry = [&] { newest = assets.reimportModelAsset(packed); };
    require(!assets.reimportModelAsset(packed) && newest && assets.loadModelAsset(packed) == newest &&
        assets.getMeshResourceStats().uploadCount == uploads + 1, "late candidate replaced a newer revision");

    const ModelSource legacy{"tests/fixtures/legacy.obj"};
    auto original = assets.loadModelAsset(legacy);
    require(original && !original->meshes.front()->meshKey.empty(), "fixture has no stable mesh name");
    Scene scene("Published versions");
    require(scene.attach(Scene::instantiateModel(*original)) && scene.attach(Scene::instantiateModel(*original)),
        "failed to instantiate shared version");
    auto nodes = scene.getMeshNodes();
    require(nodes.size() == 2, "missing shared instances");
    auto& edited = *nodes[0]->getMeshes().front();
    auto& other = *nodes[1]->getMeshes().front();
    require(edited.materialAsset && edited.materialAsset == other.materialAsset && edited.geometryAsset()->resource == other.geometryAsset()->resource,
        "instances did not share source data");
    const glm::vec3 red(1, 0, 0);
    edited.materialAsset->material.diffuseColor = glm::vec3(1);
    require(edited.setMaterialOverride("baseColor", red) && edited.hasMaterialOverrides(), "instance edit failed");
    edited.materialAsset->material.roughness = .123f;
    require(edited.resolvedMaterial().diffuseColor == red && other.resolvedMaterial().diffuseColor == glm::vec3(1) &&
        edited.resolvedMaterial().roughness == .123f && other.resolvedMaterial().roughness == .123f,
        "editing color blocked roughness propagation or affected another instance");
    std::weak_ptr<MeshResource> oldResource = edited.geometryAsset()->resource;
    auto updated = assets.reimportModelAsset(legacy);
    require(updated && updated != original && edited.geometryAsset()->resource == original->meshes.front()->resource,
        "upload mutated a live scene");
    updated->meshes.front()->material->material.roughness = .625f;
    original.reset();
    auto sibling = std::make_unique<Mesh>();
    sibling->source = first->meshes.front();
    nodes[0]->addMesh(std::move(sibling));
    require(scene.attach(Scene::instantiateModel(*first), nodes[0]), "could not attach independent child");
    {
        const auto previous = extractRenderFrameInput(scene);
        require(!oldResource.expired() && scene.refreshModel(*updated) == 2, "shared refresh failed");
        const auto current = extractRenderFrameInput(scene, previous);
        std::size_t retained = 0, reset = 0;
        for (const auto& instance : current.instances) {
            const bool changed = instance.meshResource == updated->meshes.front()->resource;
            require(instance.previousWorldMatrix.has_value() != changed, "refresh invalidated unrelated motion");
            if (changed) ++reset;
            else ++retained;
        }
        require(reset == 2 && retained == 3, "missing refreshed meshes, sibling slot or child instances");
    }
    require(oldResource.expired(), "old resource did not retire after last snapshot");
    require(edited.geometryAsset()->resource == updated->meshes.front()->resource && other.geometryAsset()->resource == edited.geometryAsset()->resource &&
        edited.materialInstance->baseMaterial == updated->meshes.front()->material &&
        edited.resolvedMaterial().diffuseColor == red && edited.resolvedMaterial().roughness == .625f &&
        other.resolvedMaterial().roughness == .625f && !other.materialInstance && scene.refreshModel(*updated) == 0,
        "refresh lost instance edits or changed unrelated state");
    require(edited.materialInstance->overrides.reset("baseColor") && !edited.hasMaterialOverrides() &&
        edited.resolvedMaterial().diffuseColor == other.resolvedMaterial().diffuseColor,
        "last reset left an active override");
    auto ambiguous = Scene::instantiateModel(*first);
    require(scene.attach(std::move(ambiguous)) && scene.refreshModel(*newest) == 0, "anonymous mesh inherited a revision");
}

static void verifyCascadeAtlasFallback(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    Scene scene("Cascade atlas fallback");
    const auto demo = addViewerShadowDemo(scene, assets);
    require(demo.caster != nullptr, "could not prepare the directional atlas fallback fixture");
    Camera camera(demo.cameraPosition);
    Renderer renderer(context, assets);
    renderer.resize(64, 64);
    RenderFrameOptions options;
    const auto center = [&] {
        const auto frame = renderer.renderFrame(scene, camera, options);
        require(frame.color != nullptr, "cascade atlas failure prevented the forward pass");
        return glm::vec3(readColor(context, frame.color)[32 * 64 + 32]);
    };
    const auto single = center();
    demo.light->getLight()->directionalShadow.cascadeCount = 3;
    demo.light->getLight()->directionalShadow.visualizeCascades = true;
    const auto cascaded = center();
    require(cascaded.g > .8f && renderer.getLastRenderGraphStats().failedPassCount == 0, "the directional atlas was not active");
    // 变更分割触发级联重画，保留已验证的单区深度作为同帧回退。
    demo.light->getLight()->directionalShadow.cascadeCount = 4;
    context.rejectDirectionalCascadeTile = true;
    require(glm::length(center() - single) < .01f && renderer.getLastRenderGraphStats().failedPassCount == 1,
        "a partly written atlas was sampled instead of the same-frame single shadow map");
    context.rejectDirectionalCascadeTile = false;
    demo.light->getLight()->directionalShadow.cascadeCount = 3;
    require(glm::length(center() - cascaded) < .01f && renderer.getLastRenderGraphStats().failedPassCount == 0,
        "the directional atlas did not recover on the next frame");
    std::cout << "OpenGL rejected a partial directional atlas, used the single shadow and recovered\n";
}

static void verifyTransferRetirement(FaultInjectingContext& context) {
    enum class Case { QueryFailure, Cancel, Lost, SlowQuery, SlowFailure };
    for (auto mode : {Case::QueryFailure, Case::Cancel, Case::Lost, Case::SlowQuery, Case::SlowFailure}) {
        AssetManager assets(context, ".");
        UploadProbe probe;
        auto controlled = std::make_unique<ManualModelExecutor>();
        auto& tasks = *controlled;
        ModelLoadQueue queue(assets, 9, 1, std::move(controlled));
        auto id = queue.request(ModelSource{"tests/fixtures/packed.gltf"}, 1).value();
        tasks.finish(0);
        if (mode == Case::SlowFailure) {
            context.slowFailure = true;
            require(queue.poll({1024, 1.0}).value().status == ModelStatus::Failed &&
                queue.lastFrame().slowUploads == 1 && !queue.lastFrame().submittedCount, "failed upload time missing");
            continue;
        }
        context.nextProbe = &probe;
        const UploadBudget whole{1024, 10000.0};
        AssetMemorySurvey waiting;
        queue.collectMemory(waiting);
        require(waiting.stats().decoded && waiting.stats().models == 1, "decoded upload missing from snapshot");
        require(!queue.poll(whole) && queue.lastFrame().inFlightBytes == 4, "test upload not pending");
        AssetMemorySurvey pending;
        queue.collectMemory(pending);
        require(pending.stats().staging == 4, "pending staging missing from snapshot");
        auto expected = ModelStatus::Failed;
        if (mode == Case::QueryFailure) {
            probe.failQuery = true;
            require(!queue.poll(whole) && !queue.poll(whole) && !probe.destroyed &&
                queue.lastFrame().inFlightBytes == 4, "failed query destroyed an active upload");
        } else if (mode == Case::Cancel) {
            require(queue.cancel(id) && !queue.poll(whole) && !probe.destroyed, "cancellation blocked retirement");
            expected = ModelStatus::Cancelled;
        } else if (mode == Case::Lost) {
            probe.lost = probe.failQuery = true;
        } else {
            probe.complete = probe.delay = true;
            require(!queue.poll({1024, 1.0}) && !queue.lastFrame().submittedCount &&
                queue.lastFrame().retiredBytes == 4 && probe.claimed && id.phase() == ModelPhase::WaitingForUpload, "slow query allowed another upload");
            expected = ModelStatus::Ready;
        }
        probe.complete = mode != Case::Lost;
        auto event = queue.poll(whole).value();
        require(event.status == expected && bool(event.error) == (expected == ModelStatus::Failed) &&
            probe.destroyed == 1 && probe.claimed == (expected == ModelStatus::Ready) &&
            queue.lastFrame().retiredBytes == (expected == ModelStatus::Ready ? 0 : 4) &&
            !queue.lastFrame().inFlightBytes && !queue.poll(), "invalid texture retirement or duplicate event");
        AssetMemorySurvey retired;
        queue.collectMemory(retired);
        require(!retired.stats().staging, "retired staging still counted");
    }
}

static void verifyPendingDeliveries(FaultInjectingContext& context) {
    const UploadBudget whole{1024, 10000};
    for (bool success : {true, false}) {
        AssetManager assets(context, ".");
        auto executor = std::make_unique<ManualModelExecutor>();
        auto& manual = *executor;
        ModelLoadQueue queue(assets, 14, 2, std::move(executor));
        const ModelSource source{success ? "tests/fixtures/packed.gltf" : "tests/fixtures/absent.gltf"};
        auto first = queue.request(source, 1, ModelLoadMode::ReuseMatching).value();
        auto second = queue.request(source, 2, ModelLoadMode::ReuseMatching).value();
        manual.finish(0);
        auto original = queue.poll(whole).value();
        require(second.phase() == ModelPhase::AwaitingDelivery && original.request.consumerId == 1,
            "missing deferred outcome");
        auto retry = queue.request(source, 3, ModelLoadMode::ReuseMatching).value();
        require(retry.assetRevision != first.assetRevision, "new request did not reread source");
        manual.finish(1);
        auto delayed = queue.poll(whole).value();
        require(delayed.request.consumerId == 2 && delayed.status == original.status &&
            delayed.model == original.model && second.reason() == first.reason() &&
            second.phase() == (success ? ModelPhase::Ready : ModelPhase::Failed) &&
            queue.poll(whole).value().request.consumerId == 3, "later revision changed a pending outcome");
    }

    {
        AssetManager shared(context, ".");
        auto executor = std::make_unique<ManualModelExecutor>();
        auto& tasks = *executor;
        ModelLoadQueue groups(shared, 16, 2, std::move(executor));
        const ModelSource red{"tests/fixtures/red.gltf"};
        require(groups.request(red, 0, ModelLoadMode::ReuseMatching).has_value(), "first group rejected");
        const auto other = groups.request(ModelSource{"tests/fixtures/green.gltf"}, 1).value();
        tasks.finish(1);
        for (unsigned int i = 0; i < 2; ++i) {
            auto transient = groups.request(red, 2, ModelLoadMode::ReuseMatching).value();
            require(groups.cancel(transient) && groups.poll(whole), "missing event under cancellation traffic");
        }
        require(other.phase() == ModelPhase::Ready, "another group's cancellations starved delivery");
    }

    AssetManager assets(context, ".");
    UploadProbe probe;
    auto executor = std::make_unique<ManualModelExecutor>();
    auto& manual = *executor;
    ModelLoadQueue queue(assets, 15, 1, std::move(executor));
    const ModelSource source{"tests/fixtures/packed.gltf"};
    auto live = queue.request(source, 0, ModelLoadMode::ReuseMatching).value();
    manual.finish(0);
    context.nextProbe = &probe;
    for (int i = 1; i <= 5 && live.phase() != ModelPhase::Ready; ++i) {
        auto transient = queue.request(source, i, ModelLoadMode::ReuseMatching).value();
        require(queue.cancel(transient), "transient cancellation failed");
        probe.complete = i >= 3;
        require(queue.poll(whole).has_value(), "lost event during cancellation burst");
        if (i == 1) require(live.phase() == ModelPhase::InFlight, "transfer did not start");
    }
    require(live.phase() == ModelPhase::Ready && probe.destroyed == 1 && probe.claimed &&
        queue.lastFrame().inFlightBytes == 0 && assets.getMeshResourceStats().uploadCount == 1 &&
        queue.poll().value().status == ModelStatus::Cancelled && !queue.pending(),
        "cancellation traffic starved shared upload or retirement");
}

static void verifySubscriptionCallbacks(FaultInjectingContext& context) {
    const ModelSource source{"tests/fixtures/red.gltf"};
    const UploadBudget whole{1024, 10000};
    int firstCalls = 0, secondCalls = 0, closeCalls = 0;
    bool nestedPollBlocked = false, closeRejected = false;
    std::optional<ModelRequest> second;
    AssetManager assets(context, ".");
    auto executor = std::make_unique<ManualModelExecutor>();
    auto& manual = *executor;
    auto& queue = assets.initializeModelRequests(29, 1, std::move(executor));
    auto first = assets.request(source, 1).value();
    require(first.onCompletion([&](const ModelCompletion&) {
        ++firstCalls;
        second = assets.request(source, 2);
        if (second) {
            // 让第二项可交付，避免队列恰好为空而误判递归保护生效。
            manual.finish(1);
            const auto frame = queue.lastFrame().frame;
            nestedPollBlocked = !queue.poll(whole) && queue.lastFrame().frame == frame;
        }
        throw std::runtime_error("injected subscriber exception");
    }) && !first.onCompletion([](const auto&) {}), "callback was replaced");
    manual.finish(0);
    auto ready = queue.poll(whole).value();
    require(firstCalls == 1 && second && nestedPollBlocked && ready.model &&
        first.phase() == ModelPhase::Ready && !first.onCompletion([](const auto&) {}),
        "throwing callback lost terminal state or prevented submission");

    require(second->onCompletion([&](const ModelCompletion&) { ++secondCalls; }), "retry callback rejected");
    require(queue.poll(whole).value().model == ready.model && !queue.poll() && secondCalls == 1 &&
        firstCalls == 1 && queue.pending() == 0, "nested request lost or duplicate callback");

    auto closing = assets.request(source, 3).value();
    require(closing.onCompletion([&](const ModelCompletion& result) {
        ++closeCalls;
        closeRejected = result.status == ModelStatus::Cancelled && !assets.request(source, 4);
        throw std::runtime_error("injected close callback exception");
    }), "close callback rejected");
    queue.close();
    require(queue.poll().value().status == ModelStatus::Cancelled && closeRejected &&
        closeCalls == 1 && !queue.poll() && !queue.pending(), "closing callback escaped or ran twice");
}

static void verifyViewerDelivery(FaultInjectingContext& context) {
    for (bool observerFirst : {false, true}) {
        for (bool cancelObserver : {false, true}) {
            int delivered = 0;
            ModelStatus received = ModelStatus::Failed;
            AssetManager assets(context, ".");
            Scene scene("shared viewer");
            ViewerModelImport loader(assets, scene, {});
            const ModelSource source{"tests/fixtures/red.gltf"};
            if (!observerFirst) loader.start(scene, source.path);
            auto observer = assets.request(source, scene.getInstanceId()).value();
            require(observer.onCompletion([&](const ModelCompletion& event) {
                ++delivered;
                received = event.status;
            }), "observer registration failed");
            if (observerFirst) loader.start(scene, source.path);
            if (cancelObserver) require(assets.cancel(observer), "observer cancellation failed");
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (assets.pendingRequests() && std::chrono::steady_clock::now() < deadline) {
                loader.advance(scene);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            require(!assets.pendingRequests() && !loader.busy() && delivered == 1 &&
                received == (cancelObserver ? ModelStatus::Cancelled : ModelStatus::Ready) &&
                scene.getRootChildren().size() == 1 && assets.getMeshResourceStats().uploadCount == 1,
                "foreign event consumed or duplicated viewer delivery");
        }
    }
}

static void verifyProjectRequests(FaultInjectingContext& context) {
    const ModelSource source{"tests/fixtures/packed.gltf"};
    ModelRequest abandoned;
    {
        AssetManager assets(context, ".");
        require(!assets.request(source, 1), "request accepted before executor injection");
        auto& queue = assets.initializeModelRequests(17, 1, makeModelExecutor({1, 1, 1}));
        abandoned = assets.request(source, 1).value();
        auto other = assets.request(source, 2).value();
        require(other.assetRevision == abandoned.assetRevision && queue.pending() == 2,
            "manager did not share the project queue");
        // 故意不轮询，依靠项目析构排空。票据比管理器活得更久。
    }
    require(abandoned.phase() == ModelPhase::Cancelled && abandoned.reason() == ModelReason::ProjectClosed,
        "project shutdown lost outstanding ticket");
    AssetManager next(context, ".");
    auto& queue = next.initializeModelRequests(18, 1, makeModelExecutor({1, 1, 1}));
    auto replacement = next.request(source, 1).value();
    require(!queue.cancel(abandoned) && replacement.projectGeneration == 18, "old ticket crossed projects");
    queue.close();
    require(!next.request(source, 2) && queue.poll().value().status == ModelStatus::Cancelled &&
        !queue.pending(), "closed project accepted another request");
}

static void verifySharedRequests(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    const ModelSource source{"tests/fixtures/packed.gltf"};
    const UploadBudget whole{1024, 10000};
    auto executor = std::make_unique<ManualModelExecutor>();
    auto& manual = *executor;
    ModelLoadQueue queue(assets, 12, 1, std::move(executor));
    std::vector<ModelRequest> ids;
    for (unsigned int i = 0; i < 10; ++i) {
        const ModelSource alias{i % 2 ? source.path : "tests/fixtures/../fixtures/packed.gltf"};
        ids.push_back(queue.request(alias, 1, ModelLoadMode::ReuseMatching).value());
    }
    require(manual.tasks.size() == 1 && queue.pending() == 10 &&
        ids[0].phase() == ModelPhase::Queued && ids[1].subscriptionId != ids[0].subscriptionId &&
        !queue.request(ModelSource{source.path, {}, {false}}, 3, ModelLoadMode::ReuseMatching),
        "identical requests failed to share a bounded task");
    require(queue.cancel(ids[4]) && !queue.cancel(ids[4]) && queue.poll().value().request.subscriptionId ==
        ids[4].subscriptionId && ids[4].phase() == ModelPhase::Cancelled && ids[4].retryable(),
        "subscriber cancellation affected shared task");
    manual.finish(0);
    require(ids.front().phase() == ModelPhase::WaitingForUpload, "missing waiting phase");
    bool cancelled = false;
    context.afterGeometry = [&] { cancelled = queue.cancel(ids.front()); };
    std::shared_ptr<ModelAsset> shared;
    int ready = 0, stopped = 0;
    while (queue.pending()) {
        const auto event = queue.poll(whole).value();
        if (event.status == ModelStatus::Cancelled) {
            require(!event.model && event.request.subscriptionId == ids.front().subscriptionId,
                "wrong subscriber cancelled");
            ++stopped;
        } else {
            if (!shared) shared = event.model;
            require(shared && event.model == shared && event.request.phase() == ModelPhase::Ready,
                "subscribers received different versions");
            ++ready;
        }
    }
    require(cancelled && ready == 8 && stopped == 1 && !queue.poll() &&
        assets.getMeshResourceStats().uploadCount == 1, "shared upload or terminal count mismatch");

    auto a = queue.request(source, 4, ModelLoadMode::ReuseMatching).value();
    auto b = queue.request(source, 5, ModelLoadMode::ReuseMatching).value();
    require(queue.cancel(a) && queue.cancel(b), "last cancellation rejected");
    manual.finish(1);
    require(queue.poll().value().status == ModelStatus::Cancelled &&
        queue.poll().value().status == ModelStatus::Cancelled && !queue.poll() &&
        a.phase() == ModelPhase::Cancelled && b.phase() == ModelPhase::Cancelled,
        "last subscription did not stop the group");

    auto stale = queue.request(source, 6, ModelLoadMode::ReuseMatching).value();
    require(!queue.request(source, 7, ModelLoadMode::Reimport), "explicit reload merged at capacity");
    manual.finish(2);
    require(queue.poll(whole).value().model == shared && stale.phase() == ModelPhase::Ready,
        "rejected reload invalidated active version");
    const ModelSource missing{"tests/fixtures/absent.gltf"};
    auto failed = queue.request(missing, 8, ModelLoadMode::ReuseMatching).value();
    auto alsoFailed = queue.request(missing, 9, ModelLoadMode::ReuseMatching).value();
    manual.finish(3);
    require(queue.poll().value().status == ModelStatus::Failed && failed.reason() == ModelReason::ImportFailed &&
        queue.poll().value().status == ModelStatus::Failed && alsoFailed.retryable() && !queue.poll(),
        "shared failure lost retry reason");

    {
        auto ordered = std::make_unique<ManualModelExecutor>();
        auto& tasks = *ordered;
        ModelLoadQueue replacements(assets, 12, 2, std::move(ordered));
        auto old = replacements.request(source, 10, ModelLoadMode::ReuseMatching).value();
        auto next = replacements.request(source, 11, ModelLoadMode::Reimport).value();
        tasks.finish(1);
        require(replacements.poll(whole).value().status == ModelStatus::Cancelled &&
            old.reason() == ModelReason::Superseded && !old.retryable() &&
            replacements.poll(whole).value().model != shared && next.phase() == ModelPhase::Ready,
            "explicit import did not supersede previous revision");
        tasks.finish(0);
        require(!replacements.poll(), "late completion delivered twice");
    }

    auto closing = queue.request(source, 8, ModelLoadMode::ReuseMatching).value();
    queue.close();
    require(queue.poll().value().status == ModelStatus::Cancelled && !closing.retryable() &&
        closing.reason() == ModelReason::ProjectClosed, "close lost ticket reason");
}

static void verifyModelBudgets(FaultInjectingContext& context) {
    const ModelSource first{"tests/fixtures/packed.gltf", "first"};
    const ModelSource second{first.path, "second"};
    const UploadBudget full{1 << 20, 10000.};
    {
        AssetManager assets(context, ".");
        auto execution = std::make_unique<ManualModelExecutor>();
        auto& tasks = *execution;
        ModelMemoryLimits limits;
        limits.decoded = 1;
        ModelLoadQueue queue(assets, 1, 1, std::move(execution), limits);
        auto ticket = queue.request(first, 1).value();
        tasks.finish(0);
        require(queue.poll(full).value().status == ModelStatus::Failed &&
            ticket.reason() == ModelReason::PayloadLimit && ticket.retryable() &&
            queue.lastFrame().payloadRejections == 1 && !queue.lastFrame().payloadBytes &&
            !assets.getMeshResourceStats().uploadCount, "oversized decoded payload reached the device");
    }
    AssetManager assets(context, ".");
    auto execution = std::make_unique<ManualModelExecutor>();
    auto& tasks = *execution;
    ModelMemoryLimits limits;
    limits.staging = 4;
    limits.cache = 1;
    UploadProbe probe;
    ModelLoadQueue queue(assets, 1, 2, std::move(execution), limits);
    auto a = queue.request(first, 1).value();
    require(queue.request(second, 2).has_value(), "second staging test request rejected");
    tasks.finish(0);
    tasks.finish(1);
    context.nextProbe = &probe;
    require(!queue.poll(full) && queue.lastFrame().inFlightBytes == 4 &&
        queue.lastFrame().stagingDeferrals == 1 && queue.lastFrame().payloadBytes > 0,
        "an unfinished transfer did not defer its competitor");
    probe.complete = true;
    auto keep = queue.poll(full).value().model;
    require(keep && a.phase() == ModelPhase::Ready && queue.poll(full).value().model &&
        !queue.lastFrame().payloadBytes && !queue.lastFrame().inFlightBytes &&
        queue.lastFrame().peakStagingBytes >= 4 && queue.lastFrame().peakFrameBytes > 0,
        "budget not reclaimed after delivery");
    // 先前的模型不再有外部用户时才允许从软缓存淘汰，当前项目的引用仍应有效。
    require(queue.request({"tests/fixtures/red.gltf"}, 3).has_value(), "cache pressure test request rejected");
    tasks.finish(2);
    require(queue.poll(full).value().model && queue.lastFrame().reclaimedBytes &&
        !keep->meshes.empty() && keep->meshes[0]->resource->isValid(), "pressure evicted active geometry or kept unused cache");
}

static void verifySkybox(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    Scene scene("Skybox");
    MeshAsset box;
    box.hasNormals = true;
    box.material = std::make_shared<MaterialAsset>();
    box.material->shader.defines = {"MATERIAL_OUTDOOR_SKY"};
    box.material->material.doubleSided = true;
    // 与风汐岛相同的半边长。三个坐标的正负分别由顶点索引的低三位表示。
    for (unsigned i = 0; i < 8; ++i) {
        const glm::vec3 point(i & 1 ? 515.f : -515.f, i & 2 ? 515.f : -515.f, i & 4 ? 515.f : -515.f);
        box.vertices.push_back({point, glm::normalize(point)});
        box.localBounds.encapsulate(point);
    }
    box.indices = {0,1,3,0,3,2, 4,6,7,4,7,5, 0,2,6,0,6,4, 1,5,7,1,7,3, 0,4,5,0,5,1, 2,3,7,2,7,6};
    auto* node = attachViewerMesh(scene, assets, box, "test:skybox", true);
    require(node, "skybox geometry missing");
    node->getMeshes().front()->skybox = true;
    RenderFrameOptions options;
    options.exportSceneVelocity = options.exportNormalRoughness = true;
    options.captureSceneHistory = true;
    options.viewId = {1, 1};
    // 旧盒子这个角距相机约 1060 米，瞄准它时中心落在 1000 米的远裁面之外。
    Camera camera({152,68,177});
    const auto ray = glm::normalize(glm::vec3(-515,515,-515) - camera.position());
    camera.setOrientation(glm::degrees(std::atan2(ray.z, ray.x)), glm::degrees(std::asin(ray.y)));
    camera.setVerticalFov(42.f);
    const auto sample = [&](const Camera& view) {
        const auto frame = renderer.renderFrame(scene, view, options);
        auto pixels = readColor(context, frame.color);
        // 没有太阳的程序天空，地平线、天顶和云层的蓝通道均大于 0.8，清屏色为黑。
        for (const auto color : pixels) require(color.b > .8f, "skybox left part of the view uncovered");
        for (const auto value : readColor(context, frame.currentSceneHistory))
            require(value.a == 0.f, "skybox contributed finite depth to history");
        for (const auto value : readColor(context, frame.sceneNormalRoughness))
            require(value.a == 0.f, "skybox produced a screen-space reflection surface");
        for (const auto value : readColor(context, frame.sceneVelocityValidity))
            require(value.r == 0.f, "skybox produced rigid surface motion");
        return pixels;
    };
    sample(camera);
    camera.setPosition({0,0,0});
    camera.setOrientation(0, 0);
    const auto reference = sample(camera);
    Camera other({0,0,0}, {0,1,0}, -90.f, 85.f);
    options.viewId = {2, 1};
    require(reference != sample(other), "skybox orientation did not follow the view");
    options.viewId = {1, 1};
    camera.setPosition({2500,0,0});
    require(reference == sample(camera), "skybox changed with translation or with another view");
    RenderQueue queue;
    RenderQueueBuilder().build(extractRenderFrameInput(scene), camera.getView(1.f), queue);
    require(queue.stats.visibleItems == 1 && queue.shadowOrder.empty() && queue.opaqueOrder.empty(),
        "skybox entered a geometry pass or was culled");
    options.upscaler = UpscalerMode::NativeTaa;
    require(renderer.renderFrame(scene, camera, options).nativeTaaApplied, "skybox TAA did not start");
    camera.setOrientation(30, 20);
    const auto rotated = renderer.renderFrame(scene, camera, options);
    require(rotated.nativeTaaApplied && rotated.previousStableView &&
        readColor(context, rotated.currentSceneHistory) == readColor(context, rotated.temporalResolvedHistory),
        "background mixed in a previous sky direction");
    options.upscaler = UpscalerMode::Spatial;
    node->setVisible(false);
    require(readColor(context, renderer.renderFrame(scene, camera, options).color).front() == options.clearColor,
        "hidden skybox still drew");
    node->setVisible(true);

    // 同样的盒子作为普通物体时，最近面在正前方 4 - 0.515 米，应覆盖天空并保留表面深度。
    camera.setOrientation(0, 0);
    box.material = std::make_shared<MaterialAsset>();
    box.material->material.doubleSided = true;
    box.material->material.emissiveColor.r = 5.f;
    auto* foreground = attachViewerMesh(scene, assets, box, "test:skybox-foreground", false);
    require(foreground, "foreground geometry missing");
    foreground->getTransform().setLocalPosition({2504,0,0});
    foreground->getTransform().setLocalScale(glm::vec3(.001f));
    const auto mixed = renderer.renderFrame(scene, camera, options);
    const auto history = readColor(context, mixed.currentSceneHistory);
    const auto center = history[context.windowsWidth * (context.windowsHeight / 2) + context.windowsWidth / 2];
    require(center.r >= 5.f && std::abs(center.a - 3.485f) < .001f && history.front().a == 0.f,
        "foreground failed to cover the sky or lost depth writes");
    std::cout << "OpenGL skybox covered " << reference.size() << " pixels, foreground depth " << center.a << '\n';
}

static void verifyLakeSurface(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    MeshAsset plane;
    plane.hasNormals = true;
    for (glm::vec3 p : {glm::vec3(-80,0,80), glm::vec3(80,0,80), glm::vec3(80,0,-80), glm::vec3(-80,0,-80)}) {
        auto& vertex = plane.vertices.emplace_back();
        vertex.position = p;
        vertex.normal = {0,1,0};
        plane.localBounds.encapsulate(p);
    }
    plane.indices = {0,1,2,0,2,3};
    auto surface = std::make_shared<MaterialAsset>();
    surface->shader.defines = {"MATERIAL_LAKE"};
    surface->material.diffuseColor = {.04f,.37f,.51f};
    surface->material.transmission = .6f;
    surface->material.transmissionThickness = .25f;
    surface->material.alphaMode = MaterialAlphaMode::Blend;
    auto back = std::make_shared<MaterialAsset>();
    back->shader.defines = {"MATERIAL_OUTDOOR_SKY"};
    RenderFrameInput input;
    RenderInstance layer;
    layer.meshResource = mesh_test::upload(assets, "test:lake", plane);
    layer.materialAsset = back;
    layer.localBounds = plane.localBounds;
    layer.worldMatrix[3].y = -6.f;
    input.instances.push_back(layer);
    layer.materialAsset = surface;
    layer.worldMatrix[3].y = 0.f;
    input.instances.push_back(layer);
    Camera camera({0,2,3}, {0,1,0}, -90.f, -35.f);
    RenderFrameOptions options;
    auto sample = [&](float time) {
        options.time = time;
        const auto image = readColor(context, renderer.renderFrame(input, camera, options).color);
        return glm::vec3(image.at(context.windowsWidth * (context.windowsHeight / 2) + context.windowsWidth / 2));
    };
    const auto deep = sample(0);
    const auto wave = sample(1.7f);
    input.instances.front().worldMatrix[3].y = -.025f;
    const auto shore = sample(0);
    require(deep.b > deep.r && glm::length(deep - wave) > .0001f && shore.r > deep.r + .25f,
        "water lost its wave phase or shoreline depth");
    std::cout << "OpenGL lake deep / shore red " << deep.r << " / " << shore.r <<
        ", wave delta " << glm::length(deep - wave) << std::endl;

    // 水下只放一条红色发光带。折射将它移向画面中央，越界后跳回原坐标会在下缘多画一次。
    auto stripe = std::make_shared<MaterialAsset>();
    stripe->material.emissiveColor = {4.f, 0.f, 0.f};
    auto& bottom = input.instances.front();
    bottom.materialAsset = stripe;
    bottom.worldMatrix[2].z = .004f;
    bottom.worldMatrix[3] = {0.f, -6.f, -3.1f, 1.f};
    auto lake = std::make_shared<MaterialAsset>(*surface);
    lake->shader.defines.emplace_back("MATERIAL_OUTDOOR_IBL");
    lake->material.refractiveIndex = 1.333f;
    lake->material.transmissionThickness = 5.f;
    input.instances.back().materialAsset = lake;
    struct StripeCoverage {
        int bands = 0;
        int rows = 0;
    };
    const auto measureStripe = [&] {
        const auto pixels = readColor(context, renderer.renderFrame(input, camera, options).color);
        StripeCoverage coverage;
        bool inside = false;
        for (int y = 0; y < context.windowsHeight; ++y) {
            const auto pixel = pixels[y * context.windowsWidth + context.windowsWidth / 2];
            const bool red = pixel.r > pixel.g + .5f;
            if (red && !inside) ++coverage.bands;
            if (red) ++coverage.rows;
            inside = red;
        }
        return coverage;
    };
    const int bands = measureStripe().bands;
    std::cout << "OpenGL refracted lake stripe count=" << bands << '\n';
    require(bands == 1, "lake refraction lost or duplicated the submerged stripe at the viewport edge");

    // 64×64、垂直视场 45° 时，下缘首行中心射线在 y=-6 的交点为 z≈-2.159。
    // 先确认背景只亮一行，再检查折射没有把边缘纹素扩展成整片色带。
    bottom.worldMatrix[2].z = .0006f;
    bottom.worldMatrix[3].z = -2.159f;
    const int throughWater = measureStripe().rows;
    input.instances.pop_back();
    const int background = measureStripe().rows;
    std::cout << "OpenGL lake border rows background=" << background << " refracted=" << throughWater << std::endl;
    // 单行亮带经双线性过滤可影响相邻行，不应铺满视口边缘。
    require(background == 1 && throughWater <= 2, "lake refraction stretched the last background texel");
}

static void verifyModelQueue(FaultInjectingContext& context) {
    AssetManager assets(context, ".");
    const ModelSource red{"tests/fixtures/red.gltf"};
    auto executor = std::make_unique<ManualModelExecutor>();
    auto& manual = *executor;
    ModelLoadQueue queue(assets, 7, 2, std::move(executor));
    const UploadBudget wholeModel{1024 * 1024, 10000.0};
    auto first = queue.request(red, 10).value();
    manual.reject = true;
    bool guarded = false;
    manual.onSubmit = [&] {
        guarded = !queue.request(red, 100) && !queue.poll(wholeModel) && queue.pending() == 1;
    };
    require(!queue.request(red, 11) && guarded && !queue.poll(wholeModel), "rejection invalidated accepted request");
    manual.reject = false;
    auto second = queue.request(red, 12, ModelLoadMode::ReuseMatching).value();
    manual.finish(1);
    require(!queue.request(red, 13) && !assets.getMeshResourceStats().uploadCount, "capacity or worker ownership");
    auto stale = queue.poll({0, 0}).value();
    require(stale.status == ModelStatus::Cancelled && stale.request.assetRevision == first.assetRevision,
        "older request survived supersession");
    manual.finish(0);
    require(!queue.poll({0, 0}) && !queue.lastFrame().submittedCount && queue.pending() == 1,
        "zero budget started a transfer");
    auto ready = queue.poll(wholeModel).value();
    require(ready.status == ModelStatus::Ready && ready.request.assetRevision == second.assetRevision &&
        ready.request.consumerId == 12 && ready.request.projectGeneration == 7 && !queue.poll(wholeModel) &&
        ready.model == assets.loadModelAsset(red), "wrong completion or repeated event");

    Scene scene("destination");
    Scene other("other");
    auto parent = std::make_unique<SceneNode>();
    const auto parentId = parent->getId();
    require(scene.attach(std::move(parent)), "parent attach failed");
    const auto firstUploads = assets.getMeshResourceStats().uploadCount;
    require(queue.request(red, 14, ModelLoadMode::ReuseMatching).has_value(), "model request rejected");
    auto removed = scene.detach(scene.findNode(parentId));
    manual.finish(2);
    auto model = queue.poll(wholeModel).value().model;
    require(model && removed && !scene.attachModel(*model, scene.getInstanceId(), parentId) &&
        !other.attachModel(*model, scene.getInstanceId()) && scene.getRootChildren().empty() &&
        scene.attachModel(*model, scene.getInstanceId()), "late completion attached to wrong destination");

    require(model == ready.model && queue.lastFrame().submittedCount == 0 &&
        assets.getMeshResourceStats().uploadCount == firstUploads &&
        scene.attachModel(*ready.model, scene.getInstanceId()), "repeated load duplicated geometry");
    const auto instances = scene.getMeshNodes();
    // red.gltf 每个实例有两个节点，分别比较两次挂接的首节点。
    require(instances.size() == 4, "repeated load lost an instance");
    instances[0]->getTransform().setLocalPosition({3, 0, 0});
    require(instances[2]->getTransform().localPosition().x == 0 &&
        instances[0]->getMeshes().front()->geometryAsset()->resource == instances[2]->getMeshes().front()->geometryAsset()->resource,
        "shared model instances lost independent transforms");

    auto cancelled = queue.request(red, 15).value();
    manual.finish(3);
    bool nestedCancelled = false;
    context.afterGeometry = [&] { nestedCancelled = queue.cancel(cancelled) && !queue.poll(wholeModel); };
    require(queue.poll(wholeModel).value().status == ModelStatus::Cancelled && nestedCancelled && !queue.cancel(cancelled) &&
        assets.loadModelAsset(red) == model, "cancel during upload published");
    require(queue.request(ModelSource{"tests/fixtures/absent.gltf"}, 16).has_value(), "model request rejected");
    manual.finish(4);
    require(queue.poll(wholeModel).value().status == ModelStatus::Failed && !queue.poll(wholeModel), "failure terminal event");
    require(queue.request(red, 21).has_value(), "exception request rejected");
    manual.finish(5);
    context.afterGeometry = [] { throw std::runtime_error("injected geometry failure"); };
    auto failure = queue.poll(wholeModel).value();
    require(failure.status == ModelStatus::Failed && failure.error && !failure.model &&
        assets.loadModelAsset(red) == model && !queue.poll(wholeModel), "upload exception changed cache or lost diagnosis");
    auto old = queue.request(red, 22).value();
    bool cancelledOld = false;
    manual.onSubmit = [&] { cancelledOld = queue.cancel(old); };
    auto newer = queue.request(red, 23).value();
    manual.finish(7);
    manual.finish(6);
    auto cancelledEvent = queue.poll(wholeModel).value();
    auto newerEvent = queue.poll(wholeModel).value();
    require(cancelledOld && cancelledEvent.status == ModelStatus::Cancelled &&
        cancelledEvent.request.assetRevision == old.assetRevision && newerEvent.status == ModelStatus::Ready &&
        newerEvent.request.assetRevision == newer.assetRevision && assets.loadModelAsset(red) == newerEvent.model &&
        !queue.pending() && !queue.poll(wholeModel), "cancelling previous request invalidated incoming revision");
    std::shared_ptr<ModelAsset> synchronous;
    manual.onSubmit = [&] { synchronous = assets.reimportModelAsset(red); };
    require(queue.request(red, 24).has_value(), "superseded request rejected");
    manual.finish(8);
    require(synchronous && queue.poll(wholeModel).value().status == ModelStatus::Cancelled &&
        !queue.poll(wholeModel) && synchronous == assets.loadModelAsset(red), "submission overwrote synchronous reload");
    require(queue.request(red, 17).has_value(), "model request rejected");
    queue.close();
    queue.close();
    require(!queue.request(red, 18) && queue.poll(wholeModel).value().status == ModelStatus::Cancelled &&
        !queue.poll(wholeModel) && manual.tasks.empty(), "close did not drain");

    {
        AssetManager transient(context, ".");
        auto held = transient.loadModelAsset(red);
        auto mesh = held->meshes.front();
        held.reset();
        transient.releaseUnusedModels();
        require(transient.getMeshResourceStats().liveResources == 1 && !mesh->vertices.empty(),
            "trimming evicted live CPU geometry");
        mesh.reset();
        require(!transient.getMeshResourceStats().liveResources &&
            transient.getMeshResourceStats().retiredResources == 1, "last geometry reference not retired");
    }

    {
        AssetManager limited(context, ".");
        auto controlled = std::make_unique<ManualModelExecutor>();
        auto& tasks = *controlled;
        ModelLoadQueue split(limited, 8, 1, std::move(controlled));
        require(split.request(ModelSource{"tests/fixtures/packed.gltf"}, 25).has_value(), "slow upload rejected");
        tasks.finish(0);
        context.afterTexture = [] { std::this_thread::sleep_for(std::chrono::milliseconds(5)); };
        require(!split.poll({1024, 1.0}) && split.lastFrame().slowUploads == 1 &&
            split.lastFrame().submittedCount == 1 && split.lastFrame().elapsedMilliseconds >= 1.0 &&
            split.poll(wholeModel).value().status == ModelStatus::Ready, "slow upload did not stop the frame");
    }

    ModelLoadQueue worker(assets, 8);
    const auto owner = std::this_thread::get_id();
    bool onOwner = false;
    context.afterGeometry = [&] { onOwner = std::this_thread::get_id() == owner; };
    require(worker.request(red, 19).has_value(), "model request rejected");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    std::optional<ModelCompletion> event;
    while (!(event = worker.poll()) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    require(onOwner && event && event->status == ModelStatus::Ready &&
        event->model->version.content == model->version.content, "worker publication diverged");
    require(worker.request(red, 20).has_value(), "model request rejected");
    worker.close();
    require(worker.poll().value().status == ModelStatus::Cancelled && !worker.poll(), "worker shutdown terminal event");
}

static void verifyMemoryAccounting() {
    OpenGLRenderContext context;
    {
        // 每级尺寸向下取整且至少为 1。立方体保留六面，三维纹理的深度随级数减半。
        TextureDesc desc;
        desc.kind = TextureKind::Cube;
        desc.width = desc.height = 5;
        desc.mipLevels = 3;
        desc.format = TextureFormat::RGBA16_Float;
        auto cube = context.createTexture(desc);
        require(cube && context.memoryStats().current == (25 + 4 + 1) * 6 * 8, "cube mip bytes");
        desc.kind = TextureKind::ThreeD;
        desc.height = 3;
        desc.depth = 7;
        desc.format = TextureFormat::R8_UNorm;
        auto volume = context.createTexture(desc);
        require(volume && context.memoryStats().get(StorageClass::Volume) == 105 + 6 + 1, "3D mip bytes");
        auto indirect = context.createBuffer({64, BufferUsage::Indirect});
        require(indirect && context.memoryStats().get(StorageClass::Buffer) == 64, "indirect buffer bytes");
        RenderTargetDesc target;
        target.width = 8;
        target.height = 4;
        target.samples = 4;
        target.colors.emplace_back().format = TextureFormat::RGBA8_UNorm;
        require(EstimateRenderTargetBytes(target) == 8 * 4 * 4 * 4, "sample count omitted");
        if (SupportsRenderTargetSamples(context, target)) {
            RenderTarget msaa(context, target);
            require(msaa.isValid() && context.memoryStats().get(StorageClass::Multisample) == 512, "MSAA storage");
        }
        target.samples = 1;
        target.colors[0].sampler.mipmapMode = MipmapMode::Linear;
        RenderTargetPool pool(context);
        auto* acquired = pool.acquire(target);
        require(acquired && pool.stats().estimatedInUseBytes == (32 + 8 + 2 + 1) * 4, "pool mip estimate");
        pool.release(acquired);
        require(pool.stats().estimatedBytes == 172 && !pool.stats().estimatedInUseBytes &&
            context.memoryStats().get(StorageClass::Texture2D) == 172, "pool release dropped retained storage");
        // 兼容目标复用同一份存储。并发借用第二份时峰值翻倍，重复归还不能减去另一份。
        target.debugName = "second pass";
        auto* reused = pool.acquire(target);
        auto* second = pool.acquire(target);
        require(reused == acquired && reused->debugName() == target.debugName && second && second != reused &&
            pool.stats().reuseCount == 1 && pool.stats().inUseTargets == 2 && pool.stats().estimatedBytes == 344 &&
            pool.stats().peakEstimatedInUseBytes == 344, "pool reuse or peak tracking failed");
        pool.release(reused);
        pool.release(reused);
        require(pool.stats().estimatedInUseBytes == 172 && pool.stats().inUseTargets == 1, "duplicate release underflow");
        pool.release(second);
        target.width = 0;
        auto* narrow = pool.acquire(target);
        require(narrow && narrow->width() == 1, "zero-width target was not normalized");
        pool.release(narrow);
        const auto retained = pool.stats().estimatedBytes;
        require(pool.acquire(target) == narrow && pool.stats().estimatedBytes == retained &&
            pool.stats().totalTargets == 3 && pool.stats().acquireCount == 5,
            "repeated zero-width requests grew the pool or double-counted an acquisition");
        pool.release(narrow);
        pool.clear();
        require(context.memoryStats().get(StorageClass::Texture2D) == 0 && pool.stats().totalTargets == 0 &&
            pool.stats().peakEstimatedInUseBytes == 0, "pool clear retained storage");
    }
    require(!context.memoryStats().current && context.memoryStats().peak >= 1440, "texture or buffer lifetime");
    {
        AssetManager assets(context, ".");
        {
            Scene scene("Memory");
            ProjectDocument project(scene, assets, "ordinary");
            const auto model = assets.loadModelAsset("tests/fixtures/two_joints_morph.gltf");
            require(model && project.attachModel(*model), "first memory fixture");
            const auto one = projectAssetMemory(assets, scene);
            const auto gpu = context.memoryStats().current;
            require(one.models == 1 && one.geometry && one.bvh && one.animation && one.deformation && gpu,
                "incomplete CPU model payload");
            require(project.attachModel(*model) && projectAssetMemory(assets, scene).total() == one.total() &&
                context.memoryStats().current == gpu, "second instance duplicated storage");
            std::cout << "Memory shared pair CPU=" << one.total() << " GL=" << gpu << '\n';
        }
        assets.releaseUnusedModels();
        AssetMemorySurvey empty;
        assets.collectMemory(empty);
        require(!empty.stats().total() && !context.memoryStats().current, "released model still counted");
        MeshAsset mesh;
        mesh.vertices.resize(3);
        mesh.vertices[1].position.x = 1;
        mesh.vertices[2].position.y = 1;
        mesh.indices = {0, 1, 2};
        mesh.indexType = IndexType::UInt16;
        auto source = assets.loadProceduralMesh("memory-triangle", mesh);
        const auto before = context.memoryStats();
        require(source && before.get(StorageClass::Index) == 6, "16-bit index bytes");
        auto edited = assets.editMesh(*source, {{{0, 3}, std::nullopt, MeshBasisMode::Normals}});
        const auto after = context.memoryStats();
        require(edited && after.current == before.current + 3 * sizeof(MeshVertex) &&
            after.get(StorageClass::Index) == 6, "edit duplicated shared index buffer");
        AssetMemorySurvey survey;
        assets.collectMemory(survey);
        survey.add(edited.get());
        require(survey.stats().geometry == 6 * (sizeof(MeshVertex) + sizeof(unsigned int)), "CPU copy missing");
        edited.reset();
        require(context.memoryStats().current == before.current, "edited VBO survived release");
        std::cout << "Memory edited GL=" << before.current << "->" << after.current <<
            "->" << context.memoryStats().current << " sharedIndex=6\n";
    }
    require(!context.memoryStats().current, "geometry outlived cache");
}

static void run() {
    verifyMemoryAccounting();
    verifyFlyCamera();
    Logger::Initialize("logs/material-regression", false);
    FaultInjectingContext context;
    context.windowsWidth = context.windowsHeight = 64;
    // 先测试刻意构造的无效 GL 输入，再开始统计意料之外的调试错误。
    checkOpenGLFailureBoundaries(context);
    verifySceneErrorBoundary(context);
    verifyMeshPipelineBindings();
    verifyUniformBindingBoundary(context);
    rigid_instancing_test::verify();
    particle_test::verify(readColor);
    velocity_binding_test::verify();
    directional_cache_test::verify();
    verifyTemporalCoverage(context, readColor);
    verifyCascadeAtlasFallback(context);
    if (glDebugMessageCallback) {
        glEnable(GL_DEBUG_OUTPUT); glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
        glDebugMessageCallback([](GLenum, GLenum type, GLuint, GLenum severity, GLsizei, const GLchar* message, const void*) {
            if (type == GL_DEBUG_TYPE_ERROR || severity == GL_DEBUG_SEVERITY_HIGH)
            {
                ++debugErrorCount;
                Logger::Error(std::string("OpenGL debug: ") + message);
            }
        }, nullptr);
    }
    AssetManager assets(context, ".");
    verifyTextureRequests(context);
    verifyTextureEditing(context);
    verifyProjectDocument(context);
    verifyMeshProject(context);
    verifyNonFiniteMaterialSection(context);
    verifyProjectMaterials(context);
    verifySkinnedPlacement();
    verifySharedSkinExtraction(context);
    verifyModelPlayback(context);
    verifyInstanceMorphOverride(context);
    verifyAuthoredRootPalette(context);
    checkMaterialPreview(assets);
    checkTransformHistory(assets);
    checkModelImportRetry(context, assets);
    verifyModelPublication(context);
    verifyTexturePriority(context);
    verifyModelQueue(context);
    verifyModelBudgets(context);
    verifySkybox(context);
    verifyLakeSurface(context);
    verifySharedRequests(context);
    verifyProjectRequests(context);
    verifyViewerDelivery(context);
    verifySubscriptionCallbacks(context);
    verifyPendingDeliveries(context);
    verifyTransferRetirement(context);
    auto red = assets.loadModelAsset("tests/fixtures/red.gltf");
    auto green = assets.loadModelAsset("tests/fixtures/green.gltf");
    require(red && green && red->meshes.size() == 1, "shared source mesh import failed");
    require(red == assets.loadModelAsset("tests/fixtures/../fixtures/red.gltf"), "model path alias duplicated import");
    const auto absoluteRed = std::filesystem::absolute("tests/fixtures/red.gltf");
    require(red == assets.loadModelAsset(absoluteRed.string()), "absolute model path duplicated relative import");
    const auto nativeUV = assets.loadModelAsset(ModelSource{"tests/fixtures/red.gltf", {}, {false}});
    require(nativeUV && nativeUV != red && nativeUV->version.key != red->version.key,
        "import options collided in model cache");
    AssetManifest manifest;
    const auto id = manifest.registerSource("tests/fixtures/red.gltf");
    const auto initial = assets.loadModelAsset(ModelSource{manifest.source(id), id});
    require(initial && manifest.relocate(id, "tests/fixtures/green.gltf"), "manifest relocation failed");
    const ModelSource moved{manifest.source(id), id};
    const auto replacement = assets.reimportModelAsset(moved);
    require(replacement && replacement != initial && initial->version.key == replacement->version.key &&
        initial->version.content != replacement->version.content && assets.loadModelAsset(moved) == replacement,
        "explicit reload did not update the stable asset");
    verifyMeshRanges(context);
    {
        AssetManager primitiveAssets(context, ".");
        verifyMeshPrimitives(primitiveAssets, context);
        verifyMeshEditing(context, primitiveAssets);
    }
    verifyExtractedInstanceKeys(red->meshes.front());
    verifyMaterialSnapshots(red->meshes.front()->resource);
    Material& r = red->meshes[0]->material->material;
    Material& g = green->meshes[0]->material->material;
    require(r.hasDiffuseMap() && g.hasDiffuseMap(), "embedded base color missing");
    auto linear = assets.loadTexture2D("resources/textures/wood.png", false);
    auto srgbTexture = assets.loadTexture2D("resources/textures/wood.png", true);
    require(linear && srgbTexture && linear != srgbTexture, "color-space texture cache collision");
    verifyEquivalentInstances(red->meshes.front()->resource, linear, srgbTexture);
    require(linear->desc().format == TextureFormat::RGBA8_UNorm &&
        srgbTexture->desc().format == TextureFormat::RGBA8_SRGB, "texture color space is not part of its RHI format");
    context.bindTexture2D(0, linear.get());
    GLint linearFormat = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &linearFormat);
    require(linearFormat == GL_RGBA8, "linear image did not allocate linear GL storage");
    require(srgbTexture == assets.loadTexture2D("resources/textures/../textures/wood.png", true), "equivalent path duplicated texture");
    require(r.diffuseMap != g.diffuseMap, "different model embedded images collided");
    require(!r.hasNormalMap(), "missing normal enabled its channel");
    auto packed = assets.loadModelAsset("tests/fixtures/packed.gltf");
    require(packed && !packed->meshes.empty(), "packed MR model import failed");
    const Material& packedMaterial = packed->meshes[0]->material->material;
    require(packedMaterial.hasMetallicRoughnessMap(), "combined MR texture semantic lost");
    require(packedMaterial.hasAoMap(), "occlusion texture semantic lost");
    require(std::abs(packedMaterial.occlusionStrength - .4f) < .001f, "occlusion strength lost");
    require(packedMaterial.hasNormalMap(), "normal texture semantic lost");
    require(std::abs(r.metallic - .3f) < .001f && std::abs(r.roughness - .7f) < .001f,
        "PBR factors were not imported");
    require(std::abs(r.emissiveColor.y - .3f) < .001f, "emissive factor missing");
    require(r.alphaMode == MaterialAlphaMode::Mask && r.doubleSided && !r.isTransparent(),
        "alpha/double-sided semantics missing");
    context.bindTexture2D(0, r.diffuseMap.get());
    GLint format = 0; glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
    require(format == GL_SRGB8_ALPHA8, "base color is not sRGB storage");
    unsigned char pixel[4] = {}; glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    require(pixel[0] == 255 && pixel[1] == 0, "wrong red embedded texture");
    context.bindTexture2D(0, g.diffuseMap.get());
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    require(pixel[0] == 0 && pixel[1] == 255, "wrong green embedded texture");
    auto legacy = assets.loadModelAsset("tests/fixtures/legacy.obj");
    require(legacy && !legacy->meshes.empty(), "legacy model import failed");
    const Material& old = legacy->meshes[0]->material->material;
    require(!old.hasNormalMap() && !old.hasReflectionMap(), "legacy aliases enabled wrong channels");
    require(old.workflow != MaterialWorkflow::MetallicRoughness, "legacy model misclassified as MR");
    require(std::abs(old.diffuseColor.y - .5f) < .001f && old.isTransparent(), "legacy factors missing");
    require(!assets.loadTexture2D("tests/fixtures/missing.png"), "missing texture returned a usable resource");
    require(!assets.loadEmbeddedTexture2D("bad", reinterpret_cast<const unsigned char*>("bad"), 3), "bad image decoded");
    auto shader = assets.getShaderLibrary().get(ShaderHandle(ShaderLibrary::DefaultLitShaderName(), {"MATERIAL_NORMAL_MAP"}));
    require(shader && shader->isValid(), "PBR variant failed");
    {
        // 直接请求已注册宏的组合也应能编译。通过材质切到 Toon 时则应去掉 Lit 专用宏。
        MaterialAsset terrain;
        terrain.shader = ShaderHandle(ShaderLibrary::DefaultLitShaderName(),
            {"MATERIAL_TERRAIN_DETAIL", "MATERIAL_FOLIAGE_LIGHTING", "MATERIAL_TOON"});
        auto combined = assets.getShaderLibrary().get(terrain.shader);
        require(combined && combined->isValid(), "explicit outdoor Toon variant failed");
        terrain.material.shadingModel = ShadingModel::Toon;
        terrain.material.terrainDetail = true;
        terrain.material.foliageLighting = true;
        auto handle = MaterialSystem::resolveShaderHandle(&terrain, terrain.material, false);
        require(handle.defines == std::vector<std::string>{"MATERIAL_TOON"}, "Toon retained Lit-only flags");
    }
    {
        MaterialSystem::PassBindings bindings;
        Mesh mesh;
        std::weak_ptr<const Material> previous;
        const auto beforeMaps = context.textureBindings;
        for (float roughness : {.125f, .75f}) {
            require(mesh.setMaterialOverride("roughness", roughness), "snapshot setup failed");
            auto snapshot = std::make_shared<const Material>(mesh.resolvedMaterial());
            require(bindings.bind(context, snapshot, *shader) && previous.expired(),
                "different snapshots reused a binding or retained the old material");
            require(!bindings.bind(context, snapshot, *shader), "stable snapshot was rebound");
            previous = snapshot;
            snapshot.reset();
            require(!previous.expired(), "binding cache borrowed a temporary snapshot");
        }
        // 首次清空十个材质槽。粗糙度变化不重绑贴图，随后只切换并清除基础色一槽。
        require(context.textureBindings == beforeMaps + 10, "scalar edits rebound identical material maps");
        Material next;
        next.diffuseMap = srgbTexture;
        bindings.bind(context, std::make_shared<const Material>(next), *shader);
        GLint bound = 0;
        glActiveTexture(GL_TEXTURE2);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        require(bound && context.textureBindings == beforeMaps + 11, "adding a map touched unrelated slots");
        next.diffuseMap.reset();
        bindings.bind(context, std::make_shared<const Material>(next), *shader);
        glActiveTexture(GL_TEXTURE2);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        require(!bound && context.textureBindings == beforeMaps + 12, "removing a map leaked a texture binding");

        // 即使快照和程序相同，裁剪路径也只应写基础色槽，返回完整路径必须重新建立所有绑定。
        next.alphaMode = MaterialAlphaMode::Mask;
        next.diffuseMap = srgbTexture;
        const auto mask = std::make_shared<const Material>(next);
        const auto coverage = MaterialSystem::Inputs::Coverage;
        const auto beforeMask = context.textureBindings;
        require(bindings.bind(context, mask, *shader, coverage) &&
            !bindings.bind(context, mask, *shader, coverage) && context.textureBindings == beforeMask + 1,
            "mask-only binding wrote unrelated texture slots");
        require(bindings.bind(context, mask, *shader) && context.textureBindings == beforeMask + 11,
            "full material inherited incomplete mask bindings");
        require(bindings.bind(context, mask, *shader, coverage) && context.textureBindings == beforeMask + 12,
            "mask binding was skipped after full material");
    }
    require(shader == assets.getShaderLibrary().getPass(
        ShaderHandle(ShaderLibrary::DefaultLitShaderName(), {"MATERIAL_NORMAL_MAP"}), ShaderPassType::Forward),
        "getPass ignored ShaderHandle defines");
    require(shader == assets.getShaderLibrary().getPass(
        ShaderHandle(ShaderLibrary::DefaultLitShaderName(), {"MATERIAL_NORMAL_MAP"}),
        ShaderPassType::Forward, {"MATERIAL_NORMAL_MAP"}), "variant defines were not deduplicated");
    MaterialInstance addedNormal(red->meshes[0]->material);
    require(addedNormal.overrides.set("map.normal", packedMaterial.normalMap), "normal edit failed");
    const auto addedHandle = MaterialSystem::resolveShaderHandle(red->meshes[0]->material.get(), &addedNormal, true);
    require(assets.getShaderLibrary().get(addedHandle) == shader, "instance normal did not select normal variant");
    require(!r.hasNormalMap(), "instance changed shared material");
    MaterialInstance removedNormal(packed->meshes[0]->material);
    require(removedNormal.overrides.set("map.normal", MaterialTexture{}), "normal clear failed");
    const auto removedHandle = MaterialSystem::resolveShaderHandle(packed->meshes[0]->material.get(), &removedNormal, true);
    require(assets.getShaderLibrary().get(removedHandle) != shader, "removed instance normal retained normal variant");
    require(packedMaterial.hasNormalMap(), "removing instance map changed shared material");
    const auto noBasis = MaterialSystem::resolveShaderHandle(packed->meshes[0]->material.get(), nullptr, false);
    require(assets.getShaderLibrary().get(noBasis) == assets.getShaderLibrary().get(removedHandle),
        "mesh without tangent basis selected normal variant");
    {
        // 同一快照交替用于两种几何能力，不能让第一次解析的法线宏污染后续队列项。
        RenderFrameInput input;
        RenderInstance draw;
        draw.meshResource = red->meshes.front()->resource;
        draw.materialAsset = packed->meshes.front()->material;
        input.instances.assign(4, draw);
        input.instances[0].supportsNormalMapping = input.instances[2].supportsNormalMapping = true;
        RenderQueue queue;
        RenderQueueBuilder{}.build(input, CameraView{}, queue);
        require(queue.opaqueOrder.size() == 4 && queue.shadowOrder.size() == 4,
            "mixed tangent basis fixture lost a draw");
        for (const auto index : queue.opaqueOrder) {
            const auto& item = queue.items[index];
            const auto& defines = item.shader().defines;
            const bool normal = std::find(defines.begin(), defines.end(), "MATERIAL_NORMAL_MAP") != defines.end();
            require(normal == item.supportsNormalMapping && item.material == queue.opaqueItems()[0].material,
                "shared material confused geometry-specific normal variants");
        }
    }
    checkRhiTextureUpload(context);
    shader->use(); IBLSystem::bindToShader(context, *shader, nullptr);
    Material full; full.workflow = MaterialWorkflow::MetallicRoughness;
    full.diffuseMap = r.diffuseMap; full.normalMap = r.diffuseMap;
    full.metallicMap = r.diffuseMap; full.roughnessMap = r.diffuseMap;
    full.aoMap = r.diffuseMap; full.emissiveMap = r.diffuseMap;
    Material empty, single; single.workflow = MaterialWorkflow::MetallicRoughness;
    single.roughnessMap = r.diffuseMap;
    context.bindTexture2D(0, r.diffuseMap.get());
    GLint expectedBound = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &expectedBound);
    require(expectedBound != 0, "test texture was not bound");
    // 零顶点绘制同样核对着色器的实际输入，使用带三维位置的模型布局。
    const auto* numericGeometry = red->meshes.front()->resource->geometry();
    require(numericGeometry != nullptr, "numeric fixture geometry failed");
    for (const Material* m : {&full, &empty, &single, &empty, &full}) {
        MaterialSystem::bindMaterial(context, *m, *shader);
        require(boundBlockInt(context, *numericGeometry, *shader, "hasNormalMap") == int(m->hasNormalMap()), "stale normal flag");
        require(boundBlockInt(context, *numericGeometry, *shader, "hasDiffuseMap") == int(m->hasDiffuseMap()), "stale diffuse flag");
        require(uniform(*shader, "roughnessMap") == 7, "roughness slot moved");
        glActiveTexture(GL_TEXTURE3); GLint bound = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        require(bound == (m->hasNormalMap() ? expectedBound : 0), "stale normal binding");
        const GLuint program = currentProgram();
        glValidateProgram(program); GLint valid = 0; glGetProgramiv(program, GL_VALIDATE_STATUS, &valid);
        require(valid == GL_TRUE, "sampler validation failed with disabled IBL");
    }

    GraphicsPipeline facingPipeline;
    facingPipeline.shader = shader.get();
    facingPipeline.rasterizationState.cullMode = CullMode::Back;
    facingPipeline.rasterizationState.frontFaceDir = FrontFaceDir::CW;
    context.bindPipeline(facingPipeline);
    facingPipeline.rasterizationState.cullMode = CullMode::None;
    facingPipeline.rasterizationState.frontFaceDir = FrontFaceDir::CCW;
    context.bindPipeline(facingPipeline);
    GLint frontFace = 0;
    glGetIntegerv(GL_FRONT_FACE, &frontFace);
    require(!glIsEnabled(GL_CULL_FACE) && frontFace == GL_CCW,
        "double-sided pipeline inherited the previous front-face winding");

    // 把实际渲染路径使用的 GGX 函数结果写入浮点目标，直接比较数值。
    const auto defaultLitSource = shader_source::expandIncludes("resources/shaders/default_lit.frag");
    require(defaultLitSource.loaded, "default lit fragment could not be expanded");
    std::string fragment = defaultLitSource.text;
    auto main = fragment.find("void main()"); require(main != std::string::npos, "main missing");
    fragment.replace(main, 11, "void unusedMain()");
    fragment += "\nvoid main(){ SceneColor=vec4(DistributionGGX(vec3(0,0,1),vec3(0,0,1),0.1),0,0,1); }";
    auto numeric = compileTestShader(context, "GGX regression", "#version 420 core\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.0-1.0,0,1);}", fragment.c_str());
    TextureDesc floatTarget;
    floatTarget.width = floatTarget.height = 1;
    floatTarget.format = TextureFormat::RGBA32_Float;
    floatTarget.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled;
    floatTarget.debugName = "material numeric regression";
    auto target = context.createTexture2D(floatTarget);
    require(target != nullptr, "numeric color attachment allocation failed");
    FrameBufferInfo fbo; ColorAttachment color; color.texture = target.get();
    color.clearColor = glm::vec4(0); fbo.colorAttachments.push_back(color);
    require(context.beginRendering(fbo), "numeric framebuffer failed"); glViewport(0,0,1,1); glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_CULL_FACE);
    numeric->use();
    context.draw(*numericGeometry, 0, 3, PrimitiveTopology::Triangles);
    float result[4]={}; glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,result);
    require(std::abs(result[0] - 3183.09886f) < 1.0f, "GGX low-roughness peak was crushed");
    const char* surfaceVertex = R"(#version 420 core
out VS_OUT { vec3 FragPos; vec3 Normal; vec2 TexCoords; vec2 TexCoords1; vec4 FragPosLightSpace; mat3 TBN; } vs_out;
void main() {
    vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);
    gl_Position=vec4(p*2.0-1.0,0,1);
    vs_out.FragPos=vec3(0); vs_out.Normal=vec3(0,0,1); vs_out.TexCoords=vec2(.5); vs_out.TexCoords1=vec2(0);
    vs_out.FragPosLightSpace=vec4(0,0,0,1); vs_out.TBN=mat3(1);
})";
    auto body = fragment.rfind("void main()");
    fragment.erase(body);
    fragment += "void main(){SceneColor=vec4(sampleMetallicRoughness(),getAmbientOcclusion(),1);}";
    auto channels = compileTestShader(context, "packed channels regression", surfaceVertex, fragment.c_str());
    MaterialSystem::bindMaterial(context, packedMaterial, *channels);
    context.draw(*numericGeometry, 0, 3, PrimitiveTopology::Triangles);
    glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,result);
    require(std::abs(result[0]-.3f*224.f/255.f)<.001f, "metallic used wrong channel/color space");
    require(std::abs(result[1]-.7f*128.f/255.f)<.001f, "roughness used wrong channel/color space");
    require(std::abs(result[2]-(.6f+.4f*32.f/255.f))<.001f, "AO channel/strength incorrect");
    auto surface = compileTestShader(context, "untextured surface regression", surfaceVertex, defaultLitSource.text.c_str());
    IBLSystem::bindToShader(context, *surface, nullptr); surface->setVec3("viewPos",0,0,1);
    Material plain; plain.ambientColor=glm::vec3(1); plain.diffuseColor=glm::vec3(.2f,.4f,.6f); plain.opacity=.25f;
    for (auto mode : {MaterialAlphaMode::Opaque, MaterialAlphaMode::Blend, MaterialAlphaMode::Mask}) {
        plain.alphaMode=mode; require(context.beginRendering(fbo), "material framebuffer failed"); MaterialSystem::bindMaterial(context, plain, *surface);
        context.draw(*numericGeometry, 0, 3, PrimitiveTopology::Triangles);
        glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,result);
        if(mode==MaterialAlphaMode::Mask) require(std::abs(result[0])<1e-5f, "masked fragment was not discarded");
        else {
            require(std::abs(result[0]-.2f)<1e-5f, "untextured material sampled stale image");
            require(std::abs(result[3]-(mode==MaterialAlphaMode::Blend?.25f:1.f))<1e-5f, "alpha mode output incorrect");
        }
    }
    context.endRendering();
    require(glGetError() == GL_NO_ERROR, "GL error during binding/numeric tests");
    {
        Renderer renderer(context, assets); Scene scene("material regression");
        Camera camera(glm::vec3(0,0,3));
        auto& shaders = assets.getShaderLibrary();
        const glm::vec4 clearColor(.125f, .25f, .5f, 1.0f);
        RenderFrameOptions options;
        options.clearColor = clearColor;
        const auto* frameColor = renderer.render(scene, camera, options);
        require(frameColor != nullptr, "empty scene has no frame output");
        require(renderer.getRenderStats().submittedItems == 0, "empty scene submitted geometry");
        require(frameColor->width() == 64 && frameColor->height() == 64, "empty scene viewport changed");
        const auto pixels = readColor(context, frameColor);
        for (const auto& pixel : pixels)
            require(glm::length(pixel - clearColor) < 1e-5f, "empty scene changed the clear color");

        auto readFrame = [&context](const Texture2D* texture) {
            return readColor(context, texture);
        };
        auto centerPixel = [&](const Texture2D* texture) {
            const auto color = readFrame(texture);
            return color[(texture->height() / 2) * texture->width() + texture->width() / 2];
        };
        const auto expectCenter = [&](const glm::vec4& expected) {
            require(glm::length(centerPixel(renderer.render(scene, camera, options)) - expected) < 1e-4f,
                "unexpected HDR center pixel");
        };

        {
            Scene styledScene("scene lighting styles");
            styledScene.createModel("tests/fixtures/red.gltf", assets);
            auto& key = *styledScene.addDirectionalLight(glm::vec3(-.92f, 0.f, -.39f), glm::vec3(1.f), 3.f).getLight();
            key.directionalShadow.width = 0;
            auto& mesh = *styledScene.getMeshNodes().front()->getMeshes().front();
            require(mesh.setMaterialOverride("baseColor", glm::vec3(.75f)) &&
                mesh.setMaterialOverride("metallic", 0.f) &&
                mesh.setMaterialOverride("map.baseColor", MaterialTexture{}), "neutral diffuse setup failed");
            RenderFrameOptions view;
            const auto sample = [&](SceneStyle mode, float strength = 1.f) {
                view.sceneStyle.mode = mode;
                view.sceneStyle.strength = strength;
                return centerPixel(renderer.render(styledScene, camera, view));
            };
            // 入射余弦约 0.39，落在第一个亮阶内。三种风格在 HDR 阶段就应分开。
            const auto original = sample(SceneStyle::Material);
            const auto illustrated = sample(SceneStyle::Illustrated);
            std::cout << "Scene style HDR red (original, illustrated): " << original.r << ' '
                      << illustrated.r << '\n';
            require(illustrated.r > original.r + .01f,
                "scene lighting styles did not alter direct diffuse response");
            require(glm::length(sample(SceneStyle::Illustrated, 0.f) - original) < 1e-5f &&
                glm::length(sample(SceneStyle::Material) - original) < 1e-5f &&
                mesh.resolvedMaterial().shadingModel != ShadingModel::Toon, "style leaked to the next view or material");
            // 同一片元在两种视图之间切换，户外效果不得污染材质原貌或显式 Toon。
            require(mesh.setMaterialOverride("baseColor", glm::vec3(.12f, .7f, .18f)), "leaf pigment failed");
            const auto green = sample(SceneStyle::Material);
            const auto litGreen = sample(SceneStyle::Illustrated);
            require(mesh.setMaterialOverride("foliageLighting", true), "foliage override failed");
            require(sample(SceneStyle::Illustrated).g > litGreen.g + .004f &&
                glm::length(sample(SceneStyle::Material) - green) < 1e-5f, "foliage response or bypass failed");
            require(mesh.setMaterialOverride("foliageLighting", false) &&
                mesh.setMaterialOverride("terrainDetail", true), "terrain override failed");
            require(glm::length(sample(SceneStyle::Illustrated) - litGreen) > .001f &&
                glm::length(sample(SceneStyle::Material) - green) < 1e-5f, "terrain response or bypass failed");
            require(mesh.setMaterialOverride("baseColor", glm::vec3(.75f)), "restore neutral diffuse failed");
            require(mesh.setMaterialOverride("shadingModel", ShadingModel::Toon), "toon style override failed");
            const auto authored = sample(SceneStyle::Material);
            const auto plainPasses = renderer.getLastRenderGraphStats().passCount;
            require(glm::length(sample(SceneStyle::Illustrated) - authored) < 1e-5f && glm::length(authored - original) > .01f,
                "scene override replaced an authored toon response");
            // 只有显式设置宽度时才创建检测和合成两道描边工序。
            require(mesh.setMaterialOverride("toon.outlineWidth", 2.f), "outline setup failed");
            sample(SceneStyle::Material);
            require(renderer.getLastRenderGraphStats().passCount == plainPasses + 2 &&
                renderer.getLastRenderGraphStats().failedPassCount == 0, "explicit outline passes were not isolated");
        }

        {
            require(!renderer.renderFrame(scene, camera, options).displayColor, "legacy frame unexpectedly allocated display output");
            RenderFrameOptions displayOptions = options;
            displayOptions.display.enabled = true;
            displayOptions.clearColor = glm::vec4(3.0f, .5f, .125f, .75f);
            const auto checkDisplay = [&](const RenderedFrame& frame) {
                require(frame.color && frame.displayColor && frame.color != frame.displayColor &&
                    frame.displayColor->desc().format == TextureFormat::RGBA16_Float, "display output contract changed");
                const glm::vec3 hdr(centerPixel(frame.color));
                const auto expected = glm::vec3(1.0f) - glm::exp(-hdr * displayOptions.display.exposure);
                require(glm::length(centerPixel(frame.displayColor) - glm::vec4(expected, 1.0f)) < .001f,
                    "display color did not tone map the selected HDR output");
            };
            context.failTexture = "display/tone-map:color0";
            const auto noDisplay = renderer.renderFrame(scene, camera, displayOptions);
            require(noDisplay.color && !noDisplay.displayColor &&
                glm::length(centerPixel(noDisplay.color) - displayOptions.clearColor) < 1e-5f,
                "failed display allocation invalidated HDR output");
            context.failTexture.clear();
            const auto mapped = renderer.renderFrame(scene, camera, displayOptions);
            require(glm::length(centerPixel(mapped.color) - displayOptions.clearColor) < 1e-5f,
                "tone mapping changed the borrowed HDR texture");
            checkDisplay(mapped);
            displayOptions.display.exposure = .75f;
            displayOptions.bloom.enabled = true;
            displayOptions.effect = PostProcessEffect::Ripple;
            context.failTexture = "post.ripple:color0";
            const auto bloomFallback = renderer.renderFrame(scene, camera, displayOptions);
            require(bloomFallback.color && bloomFallback.color->desc().debugName == "post/bloom:color0",
                "failed effect allocation did not fall back to Bloom");
            checkDisplay(bloomFallback);
            context.failTexture.clear();
            context.failPass = "post/bloom:color0";
            const auto withoutBloom = renderer.renderFrame(scene, camera, displayOptions);
            require(withoutBloom.color && withoutBloom.color->desc().debugName == "post.ripple:color0",
                "Ripple did not continue after the Bloom pass failed");
            checkDisplay(withoutBloom);
            const auto fallbackPixels = readColor(context, withoutBloom.color);
            context.failPass.clear();
            displayOptions.bloom.enabled = false;
            const auto standalone = renderer.renderFrame(scene, camera, displayOptions);
            require(standalone.color && readColor(context, standalone.color) == fallbackPixels,
                "Bloom failure and explicit Bloom disable produced different standalone effects");
        }
        verifyFxaa(context);
        verifySmaaFallback(context);
        verifyPostProcessSampling(context);
        verifyReplacedForwardVelocity(context);
        verifyMsaaRecovery(context);
        verifySharedContextViewHistory(context);
        verifyUnsubmittedHistory(context);
        verifyScaledTargetRecovery(context);
        verifyCancelledDynamicResize(context);
        verifyUpscaleHistoryRecovery(context);
        verifySsaa(context);
        verifySsaaBloom(context);
        verifyUpscaleFeedbackRecovery(context);
        verifyInitialSceneTargetRetry(context);

        {
            Scene resizeScene("resize and picking");
            resizeScene.createModel("tests/fixtures/red.gltf", assets);
            require(!resizeScene.getMeshNodes().empty(), "resize fixture failed to load");
            auto& root = resizeScene.getRootChildren().front()->getTransform();
            root.setLocalPosition(glm::vec3(.65f, .2f, 0.0f));
            root.setLocalScale(glm::vec3(.2f));
            auto* expectedPick = resizeScene.getMeshNodes().front();
            const glm::vec2 displaySize(80, 48); // 两倍像素密度下，帧缓冲尺寸为 160×96。
            const auto verifyPick = [&](const RenderedFrame& frame) {
                const glm::vec4 clip = frame.view.viewProjection() * glm::vec4(root.localPosition(), 1.0f);
                const glm::vec2 ndc = glm::vec2(clip) / clip.w;
                const glm::vec2 uv = ndc * glm::vec2(.5f, -.5f) + glm::vec2(.5f);
                require(uv.x > 0 && uv.x < 1 && uv.y > 0 && uv.y < 1, "resize fixture was outside the frame");
                const glm::vec2 texel = uv * glm::vec2(frame.color->width(), frame.color->height());
                const auto pixels = readFrame(frame.color);
                const auto pixel = pixels[static_cast<int>(texel.x) +
                    (frame.color->height() - 1 - static_cast<int>(texel.y)) * frame.color->width()];
                require(glm::length(pixel - clearColor) > .01f, "picking test point did not contain rendered geometry");
                require(resizeScene.pickObject(frame.view, uv * displaySize, displaySize) == expectedPick,
                    "picking did not match the displayed frame");
            };

            context.failTexture = "scene/hdr:color1";
            RenderFrameOptions displayOptions = options;
            displayOptions.display.enabled = true;
            renderer.resize(160, 96);
            const auto preserved = renderer.renderFrame(resizeScene, camera, displayOptions);
            require(preserved.color && preserved.color->width() == 64 && preserved.color->height() == 64,
                "renderer stopped producing frames after resize failed");
            require(preserved.displayColor && preserved.displayColor->width() == 64 && preserved.displayColor->height() == 64,
                "display targets changed after the scene resize failed");
            verifyPick(preserved);
            context.failTexture.clear();
            renderer.resize(160, 96);
            const auto resized = renderer.renderFrame(resizeScene, camera, displayOptions);
            require(resized.color && resized.color->width() == 160 && resized.color->height() == 96,
                "renderer resize retry failed");
            require(resized.displayColor && resized.displayColor->width() == 160 && resized.displayColor->height() == 96,
                "display targets did not resize with the scene");
            verifyPick(resized);
        }
        renderer.resize(64, 64);

        options.bloom.enabled = true;
        context.failPass = "scene/hdr:color0";
        const auto beginBefore = context.beginCount;
        require(!renderer.render(scene, camera, options) && context.beginCount == beginBefore + 1,
            "post processing read the output of a failed scene pass");
        context.failPass.clear();

        options.effect = PostProcessEffect::Afterimage;
        expectCenter(clearColor);
        options.clearColor = glm::vec4(.75f, .5f, .25f, 1.0f);
        expectCenter(glm::mix(options.clearColor, clearColor, .9f));
        options.effect = PostProcessEffect::None;
        expectCenter(options.clearColor);
        options.effect = PostProcessEffect::Afterimage;
        expectCenter(options.clearColor);
        options.clearColor = clearColor;
        renderer.resize(65, 63);
        expectCenter(clearColor);
        context.failTexture = "post/motion-b:color0";
        const auto failuresBefore = context.failedTextureCount;
        renderer.resize(67, 65);
        options.effect = PostProcessEffect::None;
        expectCenter(clearColor);
        require(context.failedTextureCount == failuresBefore, "allocated Afterimage history while the effect was off");
        options.effect = PostProcessEffect::Afterimage;
        const auto* fallback = renderer.render(scene, camera, options);
        require(context.failedTextureCount == failuresBefore + 1, "did not inject the second history allocation failure");
        require(fallback && fallback->desc().debugName == "post/bloom:color0",
            "Afterimage allocation failure did not preserve Bloom");
        context.failTexture.clear();
        std::this_thread::sleep_for(std::chrono::milliseconds(550));
        options.clearColor = glm::vec4(.125f, .25f, .75f, 1);
        const auto* recovered = renderer.render(scene, camera, options);
        require(recovered && recovered->desc().debugName == "post/motion-a:color0",
            "Afterimage did not recover without another resize");
        const auto recoveryColor = options.clearColor;
        require(glm::length(centerPixel(recovered) - recoveryColor) < 1e-4f,
            "the first recovered Afterimage frame sampled stale history");
        options.clearColor = clearColor;
        expectCenter(glm::mix(clearColor, recoveryColor, .9f));
        renderer.resize(64, 64);
        expectCenter(clearColor);
        const glm::vec4 newViewColor(.5f, .75f, .125f, 1);
        options.clearColor = newViewColor;
        {
            Scene otherScene("separate temporal view");
            require(glm::length(centerPixel(renderer.render(otherScene, camera, options)) - newViewColor) < 1e-4f,
                "Afterimage mixed the previous scene into a new scene");
        }
        options.clearColor = clearColor;
        expectCenter(clearColor);
        options.clearColor = newViewColor;
        {
            Camera otherCamera(glm::vec3(0, 0, 3));
            require(glm::length(centerPixel(renderer.render(scene, otherCamera, options)) - newViewColor) < 1e-4f,
                "Afterimage mixed frames across cameras");
        }
        expectCenter(newViewColor);
        options.clearColor = clearColor;
        options.resetMotionHistory = true;
        expectCenter(clearColor);
        options.resetMotionHistory = false;
        options.effect = PostProcessEffect::None;
        options.bloom.enabled = false;

        {
            auto firstParent = std::make_unique<SceneNode>("first parent");
            auto nextParent = std::make_unique<SceneNode>("next parent");
            auto model = Scene::instantiateModel(*red);
            auto* first = firstParent.get();
            auto* next = nextParent.get();
            auto* subtree = model.get();
            require(model && scene.attach(std::move(firstParent)) && !firstParent, "mounting first parent failed");
            require(scene.attach(std::move(nextParent)) && !nextParent, "mounting next parent failed");
            auto* sceneRoot = first->getParent();
            require(scene.findNode(sceneRoot->getId()) == sceneRoot && !scene.findNode(0),
                "scene root or empty ID resolved incorrectly");
            Scene otherScene("foreign scene");
            auto foreignOwner = std::make_unique<SceneNode>("foreign parent");
            auto* foreignParent = foreignOwner.get();
            require(otherScene.attach(std::move(foreignOwner)), "mounting foreign parent failed");
            const auto subtreeId = subtree->getId();
            auto* pickedNode = subtree->getChildren().front().get();
            const auto pickedId = pickedNode->getId();
            require(!scene.attach(std::move(model), foreignParent) && model.get() == subtree &&
                !subtree->getParent() && !scene.findNode(pickedId), "rejected attach changed ownership or lookup");
            require(scene.attach(std::move(model), first) && !model && !scene.attach(std::move(model)),
                "attach must transfer ownership exactly once");
            require(scene.getMeshNodes().size() == 2, "mounted subtree lost renderables");
            require(scene.findNode(pickedId) == pickedNode && scene.pickObject(camera, 32, 32, 64, 64) == pickedNode,
                "mounted subtree could not be picked");
            require(!scene.reparent(first, subtree), "cyclic reparent was accepted");
            next->getTransform().setLocalPosition(glm::vec3(3.0f, 0.f, 0.f));
            require(scene.reparent(subtree, next) && first->getChildren().empty() && subtree->getParent() == next,
                "reparent did not update both sides");
            require(scene.findNode(pickedId) == pickedNode, "reparent changed the child identity");
            require(!scene.pickObject(camera, 32, 32, 64, 64), "picking used the previous parent's transform");
            require(!otherScene.reparent(subtree) && !otherScene.detach(subtree), "foreign scene took a mounted node");
            require(!scene.detach(next->getParent()), "scene released its root");
            auto detached = scene.detach(subtree);
            require(detached.get() == subtree && !subtree->getParent() &&
                !scene.findNode(subtreeId) && !scene.findNode(pickedId), "detach did not transfer ownership");
            require(otherScene.attach(std::move(detached), foreignParent) && !detached &&
                otherScene.findNode(pickedId) == pickedNode, "reattach did not preserve the detached subtree");
            otherScene.detach(subtree).reset();
            require(!otherScene.findNode(pickedId) && !otherScene.findNode(subtreeId),
                "destroyed subtree resolved from its previous ID");
            require(scene.getMeshNodes().empty(), "deleted subtree left stale renderables");
            renderer.render(scene, camera, options);
            require(renderer.getRenderStats().submittedItems == 0, "deleted subtree remained in the render queue");
            scene.detach(first);
            scene.detach(next);
        }

        {
            Scene visibilityScene("hierarchy visibility");
            std::unique_ptr<SceneNode> shown(new SceneNode("visible parent"));
            std::unique_ptr<SceneNode> hidden(new SceneNode("hidden parent"));
            auto model = Scene::instantiateModel(*red);
            auto* shownParent = shown.get();
            auto* hiddenParent = hidden.get();
            auto* modelRoot = model.get();
            require(model && visibilityScene.attach(std::move(shown)), "could not attach visible branch");
            require(visibilityScene.attach(std::move(hidden)), "could not attach hidden branch");
            require(visibilityScene.attach(std::move(model), shownParent), "could not attach visibility fixture");
            hiddenParent->setVisible(false);
            auto* center = modelRoot->getChildren().front().get();
            auto* independentlyHidden = modelRoot->getChildren().back().get();
            require(center != independentlyHidden, "visibility fixture must have two children");
            independentlyHidden->setVisible(false);
            RenderFrameOptions visibilityOptions;
            visibilityOptions.clearColor = clearColor;
            require(renderer.render(visibilityScene, camera, visibilityOptions) &&
                renderer.getRenderStats().visibleItems == 1 && renderer.getRenderStats().shadowItems == 0,
                "unlit scene prepared shadow casters");
            visibilityScene.addDirectionalLight(glm::vec3(-.5f, -.8f, -.5f), glm::vec3(1), 2.0f);
            const auto expectVisibility = [&](bool visible) {
                const auto* frame = renderer.render(visibilityScene, camera, visibilityOptions);
                const auto& stats = renderer.getRenderStats();
                require(frame && stats.submittedItems == (visible ? 1u : 0u) &&
                    stats.shadowItems == (visible ? 1u : 0u), "hierarchy visibility was not shared by render and shadow");
                require(visibilityScene.pickObject(camera, 32, 32, 64, 64) == (visible ? center : nullptr),
                    "picking did not respect hierarchy visibility");
                require(visibilityScene.isVisibleInHierarchy(center) == visible &&
                    !visibilityScene.isVisibleInHierarchy(independentlyHidden), "hierarchy overwrote a node's own visibility");
                if (!visible) require(glm::length(centerPixel(frame) - clearColor) < 1e-4f,
                    "hidden subtree changed the frame color");
            };
            expectVisibility(true);
            shownParent->setVisible(false);
            expectVisibility(false);
            shownParent->setVisible(true);
            expectVisibility(true);
            require(visibilityScene.reparent(modelRoot, hiddenParent), "could not reparent into a hidden branch");
            expectVisibility(false);
            require(visibilityScene.reparent(modelRoot, shownParent), "could not reparent into a visible branch");
            expectVisibility(true);
        }

        RecoveryShaderSource debugSource("debug");
        const ShaderHandle debugHandle(ShaderLibrary::LightDebugShaderName());
        shaders.registerPass(debugHandle.name, ShaderPassType::Debug,
            {"resources/shaders/light_debug.vert", debugSource.path, ""});
        scene.addPointLight(glm::vec3(0, 0, -1), glm::vec3(0, 0, 1), 0);
        const auto withoutMarker = readFrame(renderer.render(scene, camera, options));
        const auto passCount = renderer.getLastRenderGraphStats().passCount;
        options.debugLightMarkers = true;
        require(readFrame(renderer.render(scene, camera, options)) == withoutMarker &&
            renderer.getLastRenderGraphStats().passCount == passCount, "unavailable debug shader affected the frame");
        require(!shaders.getPassStrict(debugHandle, ShaderPassType::Debug), "strict lookup returned an invalid debug shader");
        debugSource.restore("resources/shaders/light_debug.frag");
        shaders.requestReload();
        const auto withMarker = readFrame(renderer.render(scene, camera, options));
        require(renderer.getLastRenderGraphStats().passCount == passCount + 1, "missing separate light debug pass");
        require(withMarker[32 * 64 + 32].b > 3.0f &&
            withMarker[0] == withoutMarker[0], "light marker missing or changed other scene pixels");

        const auto workingDebug = shaders.getPassStrict(debugHandle, ShaderPassType::Debug);
        require(std::remove(debugSource.path.c_str()) == 0, "could not remove test source");
        shaders.requestReload();
        require(readFrame(renderer.render(scene, camera, options)) == withMarker &&
            shaders.getPassStrict(debugHandle, ShaderPassType::Debug) == workingDebug,
            "shader reload discarded the previous working program");
        debugSource.restore("resources/shaders/light_debug.frag");

        options.bloom.enabled = true;
        const auto bloomWithMarker = readFrame(renderer.render(scene, camera, options));
        options.debugLightMarkers = false;
        const auto bloomWithoutMarker = readFrame(renderer.render(scene, camera, options));
        for (size_t i = 0; i < withMarker.size(); ++i) {
            const auto bloomDelta = (bloomWithMarker[i] - withMarker[i]) -
                (bloomWithoutMarker[i] - withoutMarker[i]);
            require(glm::length(bloomDelta) < 1e-4f, "light debug pass wrote to the bloom mask");
        }

        options.bloom.enabled = false;
        scene.createModel("tests/fixtures/red.gltf", assets);
        auto* occluder = scene.getMeshNodes().front();
        auto* importedRoot = occluder;
        while (importedRoot && !importedRoot->isModelInstanceRoot()) importedRoot = importedRoot->getParent();
        require(importedRoot, "occluder is not part of the imported hierarchy");
        importedRoot->getTransform().setLocalPosition(glm::vec3(.05f, 0.f, 0.f));
        const auto noDebugOccluded = centerPixel(renderer.render(scene, camera, options));
        require(scene.pickObject(camera, 32, 32, 64, 64) == occluder, "pick did not use the renderer's world transform");
        require(std::abs(scene.getMeshNodes().back()->getTransform().worldMatrix()[3].x - 2.05f) < 1e-5f,
            "renderer did not propagate instance transform through the imported hierarchy");
        options.debugLightMarkers = true;
        expectCenter(noDebugOccluded);
        renderer.resize(97, 61);
        const auto resizedOccluded = centerPixel(renderer.render(scene, camera, options));
        options.debugLightMarkers = false;
        expectCenter(resizedOccluded);
        for (auto* object : scene.getMeshNodes()) object->setVisible(false);
        options.debugLightMarkers = true;
        require(centerPixel(renderer.render(scene, camera, options)).b > 3.0f, "resized debug FBO lost its color attachment");
        renderer.resize(64, 64);
        options.debugLightMarkers = false;

        Mesh* floor = createViewerFloor(scene, assets);
        require(floor && floor->resolvedMaterial().hasDiffuseMap(), "Viewer floor failed to load");
        auto& sun = *scene.addDirectionalLight(glm::vec3(-.5f,-.8f,-.5f), glm::vec3(1), 2).getLight();
        renderer.render(scene, camera, options);
        const auto& floorStats = renderer.getRenderStats();
        require(floorStats.visibleItems == 1 && floorStats.shadowItems == 1,
            "Viewer floor must be submitted once to each queue");
        const auto lit = shaders.getPassStrict(ShaderHandle(ShaderLibrary::DefaultLitShaderName()), ShaderPassType::Forward);
        require(lit && uniform(*lit, "hasIBL") == 0, "scene without an HDR path used IBL");
        require(boundBlockInt(context, *numericGeometry, *lit, "receiveShadows") == 1, "directional shadow did not reach the lighting pass");
        const auto shadowPasses = renderer.getLastRenderGraphStats().passCount;
        sun.directionalShadow.width = 0;
        renderer.render(scene, camera, options);
        require(renderer.getLastRenderGraphStats().passCount + 1 == shadowPasses &&
            boundBlockInt(context, *numericGeometry, *lit, "receiveShadows") == 0, "disabled shadow sampled the previous shadow target");

        sun.directionalShadow.width = 191;
        sun.directionalShadow.height = 137;
        sun.direction = glm::vec3(0, -1, 0);
        renderer.render(scene, camera, options);
        glActiveTexture(GL_TEXTURE1);
        GLint shadowWidth = 0;
        GLint shadowHeight = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &shadowWidth);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &shadowHeight);
        require(shadowWidth == 191 && shadowHeight == 137 && boundBlockInt(context, *numericGeometry, *lit, "receiveShadows") == 1,
            "renderer did not rebuild lighting for the resized shadow target");
        scene.setEnvironmentHdrPath("resources/textures/hdr/newport_loft.hdr");
        renderer.render(scene, camera, options);
        require(uniform(*lit, "hasIBL") == 1, "valid environment did not enable IBL");
        glActiveTexture(GL_TEXTURE12);
        GLint irradiance = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_CUBE_MAP, &irradiance);
        require(irradiance != 0, "IBL did not bind irradiance");

        scene.setEnvironmentHdrPath("./resources/textures/hdr/newport_loft.hdr");
        renderer.render(scene, camera, options);
        glActiveTexture(GL_TEXTURE12);
        GLint reused = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_CUBE_MAP, &reused);
        require(reused == irradiance, "unchanged resolved HDR path re-baked IBL");

        scene.setEnvironmentHdrPath("tests/fixtures/missing-environment.hdr");
        renderer.render(scene, camera, options);
        renderer.render(scene, camera, options);
        require(uniform(*lit, "hasIBL") == 0, "failed HDR path kept prior IBL");
        glActiveTexture(GL_TEXTURE12);
        glGetIntegerv(GL_TEXTURE_BINDING_CUBE_MAP, &reused);
        require(reused == 0, "disabled IBL retained the irradiance binding");
        scene.setEnvironmentHdrPath("");
        renderer.render(scene, camera, options);
        require(uniform(*lit, "hasIBL") == 0, "clearing HDR path kept IBL");
        require(!shaders.getPassStrict(ShaderHandle(ShaderLibrary::LightDebugShaderName()), ShaderPassType::Shadow),
            "strict pass lookup returned a different technique");
        require(floor->ensureMaterialInstance().overrides.set("map.baseColor", r.diffuseMap), "floor edit failed");
        require(floor->resolvedMaterial().diffuseMap == r.diffuseMap &&
            floor->materialAsset->material.diffuseMap != r.diffuseMap, "floor override changed its base asset");

        g.alphaMode=MaterialAlphaMode::Blend; g.opacity=.5f;
        scene.createModel("tests/fixtures/red.gltf", assets); scene.createModel("tests/fixtures/green.gltf", assets);
        renderer.render(scene, camera, options);
        auto* secondRed = scene.getMeshNodes()[3];
        require(secondRed->getMeshes().front()->geometryAsset()->resource == occluder->getMeshes().front()->geometryAsset()->resource &&
            std::abs(secondRed->getTransform().worldMatrix()[3].x) < 1e-5f,
            "repeated model did not share geometry with independent world transforms");
        RecoveryShaderSource radialSource("radial");
        const std::string radialTechnique = std::string(ShaderLibrary::PostProcessShaderName()) + "/radial-blur";
        shaders.registerPass(radialTechnique, ShaderPassType::Forward,
            {"resources/shaders/fullscreen.vert", radialSource.path, ""});
        options.effect = PostProcessEffect::None;
        const auto* sceneOnly = renderer.render(scene, camera, options);
        require(sceneOnly != nullptr, "could not establish the scene pass count");
        const auto scenePixels = readFrame(sceneOnly);
        const auto scenePasses = renderer.getLastRenderGraphStats().passCount;
        options.bloom.enabled = true;
        const auto bloomPixels = readFrame(renderer.render(scene, camera, options));
        const auto bloomPasses = renderer.getLastRenderGraphStats().passCount;
        require(bloomPasses == scenePasses + 5 + 4 + 1, "Bloom did not schedule five reductions, four reconstructions and a composite");
        options.effect = PostProcessEffect::RadialBlur;
        require(readFrame(renderer.render(scene, camera, options)) == bloomPixels &&
            renderer.getLastRenderGraphStats().passCount == bloomPasses, "missing radial shader did not return Bloom output");
        options.radialBlur.pixelFilter.enabled = true;
        require(readFrame(renderer.render(scene, camera, options)) == bloomPixels &&
            renderer.getLastRenderGraphStats().passCount == bloomPasses, "missing pixel radial shader did not return Bloom output");
        const auto savedBloom = options.bloom.enabled;
        options.bloom.enabled = false;
        require(readFrame(renderer.render(scene, camera, options)) == scenePixels &&
            renderer.getLastRenderGraphStats().passCount == scenePasses, "missing pixel radial shader did not return scene HDR");
        options.bloom.enabled = savedBloom;
        options.radialBlur.pixelFilter.enabled = false;
        radialSource.restore("resources/shaders/post_radial_blur.frag");
        shaders.requestReload();
        // 全量热更新同时换掉深度程序。首帧应重建阴影，下一帧恢复到只增加径向模糊。
        const auto restoredRadial = readFrame(renderer.render(scene, camera, options));
        const auto& rebuilt = renderer.getRenderStats().shadowInstancing;
        require(restoredRadial != bloomPixels && rebuilt.draws + rebuilt.singles > 0 &&
            renderer.getLastRenderGraphStats().passCount == bloomPasses + 2,
            "shader reload did not refresh both the radial effect and directional depth");
        require(readFrame(renderer.render(scene, camera, options)) != bloomPixels &&
            renderer.getLastRenderGraphStats().passCount == bloomPasses + 1, "radial pass did not recover after reload");

        for (const bool bloom : {false, true}) {
            options.bloom.enabled = bloom;
            for (const auto effect : {PostProcessEffect::None, PostProcessEffect::RadialBlur,
                PostProcessEffect::Afterimage, PostProcessEffect::Ripple}) {
                options.effect = effect;
                frameColor = renderer.render(scene, camera, options);
                require(frameColor && frameColor->width() == 64 && frameColor->height() == 64, "invalid HDR frame output");
                const bool lens = effect != PostProcessEffect::None;
                const auto expectedPasses = (bloom ? bloomPasses : scenePasses) + (lens ? 1 : 0);
                require(renderer.getLastRenderGraphStats().passCount == expectedPasses, "incorrect Bloom or lens passes");
                const auto active = renderer.getRenderTargetPoolStats().inUseTargets;
                // 残影写入跨帧持有的双缓冲，单独启用时不借用临时目标。
                const bool afterimage = effect == PostProcessEffect::Afterimage;
                const bool needsTransient = bloom || (lens && !afterimage);
                require((active != 0) == needsTransient, "unexpected transient target lifetime");
                if (afterimage)
                    require(frameColor->desc().debugName.rfind("post/motion-", 0) == 0, "missing persistent Afterimage target");
                require(glGetError() == GL_NO_ERROR, "GL error in material rendering scene");
            }
        }
        renderer.resize(97,61);
        options.effect = PostProcessEffect::None;
        options.bloom.enabled = true;
        frameColor = renderer.render(scene, camera, options);
        require(frameColor && frameColor->width() == 97 && frameColor->height() == 61, "invalid resized HDR output");
        require(glGetError() == GL_NO_ERROR, "GL error after resize");
    }
    require(debugErrorCount == 0, "OpenGL debug reported an error");
    Logger::Info("Material pipeline regression passed.");
}
int main() {
    if (!glfwInit()) return 2;
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE); glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR,4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR,2); glfwWindowHint(GLFW_OPENGL_PROFILE,GLFW_OPENGL_CORE_PROFILE);
    GLFWwindow* window=glfwCreateWindow(64,64,"material regression",nullptr,nullptr);
    if (!window) { glfwTerminate(); return 2; }
    glfwMakeContextCurrent(window); int code=0;
    if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)) code=2;
    else try { run(); std::cout << "Material pipeline regression passed\n"; }
    catch(const std::exception& error) { std::cerr << error.what() << '\n'; code=1; }
    Logger::Shutdown(); glfwDestroyWindow(window); glfwTerminate(); return code;
}
