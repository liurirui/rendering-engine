#include "gpu_test_arguments.h"
#include <Engine/Base/Logger.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/RHI/OpenGL/OpenGLRenderContext.h>
#include "compute_buffer_fixture.h"
#include "analytic_fog_fixture.h"
#include "cluster_light_fixture.h"
#include "compute_image_fixture.h"
#include "compute_sampled_fixture.h"
#include "compute_volume_fixture.h"
#include "depth_hierarchy_fixture.h"
#include "display_test_scene.h"
#include "forward_plus_fixture.h"
#include "froxel_fog_fixture.h"
#include "froxel_directional_fixture.h"
#include "froxel_local_lighting_fixture.h"
#include "froxel_local_shadow_fixture.h"
#include "froxel_temporal_fixture.h"
#include "transparent_fog_fixture.h"
#include "ibl_cache_fixture.h"
#include "luminance_meter_fixture.h"
#include "auto_exposure_fixture.h"
#include "filmic_fixture.h"
#include "scene_grade_fixture.h"
#include "depth_of_field_fixture.h"
#include "volume_profile_render_fixture.h"
#include "opaque_color_fixture.h"
#include "screen_space_ao_fixture.h"
#include "screen_space_reflection_fixture.h"
#include "scene_transmission_fixture.h"
#include "weighted_transparency_fixture.h"
#include "shader_include_fixture.h"
#include "shader_layout_fixture.h"
#include <glad.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <cmath>
#include <iostream>
#include <memory>
#include <string_view>

namespace {
using namespace realtimerenderingengine;

using compute_test::require;

std::vector<glm::vec4> readTexturePixels(OpenGLRenderContext& context, const Texture2D& texture) {
    std::vector<glm::vec4> pixels(texture.width() * texture.height());
    context.bindTexture2D(0, &texture);
    // glGetTexImage 属于纹理更新类访问，需要先同步此前的 imageStore。
    if (hasUsage(texture.desc().usage, TextureUsage::Storage)) glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, pixels.data());
    require(context.checkErrors("OpenGL compute fixture readback"), "compute fixture color output could not be read");
    return pixels;
}

glm::vec4 readTexturePixel(OpenGLRenderContext& context, const Texture2D& texture, int x, int y) {
    return readTexturePixels(context, texture)[y * texture.width() + x];
}

class TransparentFogOpenGLContext final : public OpenGLRenderContext {
public:
    void rejectNextFogMedium() { rejectMedium_ = true; }
    bool rejectedMedium() const { return rejectedMedium_; }

    bool bindPassTexture3D(std::uint32_t slot, const Texture2D& texture) override {
        if (rejectMedium_ && slot == 18 && texture.desc().debugName == "fog/medium") {
            rejectMedium_ = false;
            rejectedMedium_ = true;
            return false;
        }
        return OpenGLRenderContext::bindPassTexture3D(slot, texture);
    }

private:
    bool rejectMedium_ = false;
    bool rejectedMedium_ = false;
};

class FogIntegrationFailureContext : public OpenGLRenderContext {
public:
    using OpenGLRenderContext::dispatch;

    void failNextIntegration() { failIntegration_ = true; }
    void failNextFogHistory() { failHistory_ = true; }
    void rejectNextFilteredRead() {
        rejectFilteredRead_ = true;
        historyOutput_ = nullptr;
    }
    unsigned historySampleRequests() const { return historySampleRequests_; }
    bool filteredReadRejected() const { return filteredReadRejected_; }

    bool transitionTexture(const Texture2D& texture, TextureAccess access, const TextureSubresourceRange& range) override {
        if (access == TextureAccess::ShaderSample && texture.desc().debugName.rfind("fog/history-", 0) == 0) {
            ++historySampleRequests_;
            return false;
        }
        if (rejectFilteredRead_ && &texture == historyOutput_ && access == TextureAccess::StorageRead) {
            rejectFilteredRead_ = false;
            filteredReadRejected_ = true;
            return false;
        }
        return OpenGLRenderContext::transitionTexture(texture, access, range);
    }

    bool dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
        const std::array<std::uint32_t, 3>& groups, const std::vector<ComputeImageBinding>& images) override {
        if (failIntegration_ && images.size() == 2 && images[1].texture &&
            images[1].texture->desc().debugName == "fog/integrated") {
            failIntegration_ = false;
            return false;
        }
        const bool history = images.size() == 3 && images[1].texture &&
            images[1].texture->desc().debugName.rfind("fog/history-", 0) == 0;
        if (failHistory_ && history) {
            failHistory_ = false;
            return false;
        }
        const bool dispatched = OpenGLRenderContext::dispatch(pipeline, buffers, groups, images);
        if (dispatched && history) historyOutput_ = images[1].texture;
        return dispatched;
    }

private:
    const Texture2D* historyOutput_ = nullptr;
    bool failIntegration_ = false;
    bool failHistory_ = false;
    bool rejectFilteredRead_ = false;
    bool filteredReadRejected_ = false;
    unsigned historySampleRequests_ = 0;
};

class ClusterFailureContext final : public FogIntegrationFailureContext {
public:
    void rejectNextFill() { dispatchesUntilFailure_ = 3; }
    void rejectNextIndexTransition() { rejectIndexTransition_ = true; }
    unsigned rejectExtraShadowTile(bool reject) {
        rejectExtraShadowTile_ = reject;
        return failedExtraShadowTiles_;
    }

    bool beginRendering(FrameBufferInfo& framebuffer) override {
        const auto* depth = framebuffer.depthStencilAttachment.texture;
        // 第二块瓦片位于图集首行，保留整张图集清除和第一块瓦片的绘制。
        if (rejectExtraShadowTile_ && depth && depth->desc().debugName == "shadow/local-atlas:depth" &&
            framebuffer.area.x == framebuffer.area.width && framebuffer.area.x > 0 && framebuffer.area.y == 0) {
            ++failedExtraShadowTiles_;
            return false;
        }
        return OpenGLRenderContext::beginRendering(framebuffer);
    }

    bool dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& bindings,
        const std::array<std::uint32_t, 3>& groups) override {
        if (dispatchesUntilFailure_ && --dispatchesUntilFailure_ == 0) return false;
        return OpenGLRenderContext::dispatch(pipeline, bindings, groups);
    }

    bool transitionBuffer(const Buffer& buffer, BufferRange range, BufferAccess previous, BufferAccess next) override {
        if (rejectIndexTransition_ && next == BufferAccess::FragmentStorageRead && buffer.desc().debugName == "lighting/cluster-indices") {
            rejectIndexTransition_ = false;
            return false;
        }
        return OpenGLRenderContext::transitionBuffer(buffer, range, previous, next);
    }

private:
    unsigned dispatchesUntilFailure_ = 0;
    bool rejectIndexTransition_ = false;
    bool rejectExtraShadowTile_ = false;
    unsigned failedExtraShadowTiles_ = 0;
};

class FullscreenFailureContext : public OpenGLRenderContext {
public:
    void rejectNextCopy() { rejectNextTarget("scene/opaque-color:color0"); }
    void rejectNextTarget(const char* target) { rejectedTarget_ = target; }
    void failNextDraw(const char* target, std::size_t loadedColorCount = 0) {
        failedTarget_ = target;
        failedLoadedColorCount_ = loadedColorCount;
    }

    bool beginRendering(FrameBufferInfo& framebuffer) override {
        const auto* color = framebuffer.colorAttachments.empty() ? nullptr : framebuffer.colorAttachments.front().texture;
        if (color && rejectedTarget_ && color->desc().debugName == rejectedTarget_) {
            rejectedTarget_ = nullptr;
            return false;
        }
        const bool started = OpenGLRenderContext::beginRendering(framebuffer);
        if (started && color && failedTarget_ && color->desc().debugName == failedTarget_ &&
            (failedLoadedColorCount_ == 0 || (framebuffer.colorAttachments.size() == failedLoadedColorCount_ &&
                framebuffer.colorAttachments.front().action == AttachmentAction::Load))) {
            failedTarget_ = nullptr;
            throwOnDraw_ = true;
        }
        return started;
    }

    void draw(const Geometry& geometry, std::uint32_t first, std::uint32_t count, PrimitiveTopology topology) override {
        if (throwOnDraw_) {
            throwOnDraw_ = false;
            throw std::runtime_error("Injected fullscreen draw failure");
        }
        OpenGLRenderContext::draw(geometry, first, count, topology);
    }

private:
    const char* rejectedTarget_ = nullptr;
    const char* failedTarget_ = nullptr;
    std::size_t failedLoadedColorCount_ = 0;
    bool throwOnDraw_ = false;
};

class DepthHierarchyFailureContext final : public OpenGLRenderContext {
public:
    void failNextReduction() { fail_ = true; }

    bool dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
        const std::array<std::uint32_t, 3>& groups, const std::vector<ComputeImageBinding>& images) override {
        if (fail_ && images.size() == 2 && images[1].texture && images[1].texture->desc().debugName == "scene/hi-z") {
            fail_ = false;
            return false;
        }
        return OpenGLRenderContext::dispatch(pipeline, buffers, groups, images);
    }

private:
    bool fail_ = false;
};

class NearestStorageTextureContext final : public FullscreenFailureContext {
public:
    std::unique_ptr<Texture2D> createTexture(const TextureDesc& desc, const TextureUpload2D* initialData) override {
        if (desc.format == TextureFormat::RGBA32_Float && hasUsage(desc.usage, TextureUsage::Storage)) {
            // 模拟可存储且可最近点采样、缺少线性过滤能力的浮点格式。
            const auto& sampler = desc.sampler;
            if (sampler.minFilter == TexelFilter::Linear || sampler.magFilter == TexelFilter::Linear ||
                sampler.mipmapMode == MipmapMode::Linear) return {};
            ++nearestTextures_;
        }
        return OpenGLRenderContext::createTexture(desc, initialData);
    }

    unsigned nearestTextures() const { return nearestTextures_; }

private:
    unsigned nearestTextures_ = 0;
};

class AnalyticFogFailureContext final : public OpenGLRenderContext {
public:
    void failNextFogPreparation() { armed_ = true; }
    bool injectedNativeError() const { return injectedNativeError_; }

    bool beginRendering(FrameBufferInfo& target) override {
        if (!OpenGLRenderContext::beginRendering(target)) return false;
        const auto& colors = target.colorAttachments;
        isFogPass_ = colors.size() == 2 && colors[0].action == AttachmentAction::Load && !target.depthStencilAttachment.texture &&
            colors[0].texture && colors[0].texture->desc().debugName == "scene/hdr:color0";
        return true;
    }

    void bindPipeline(GraphicsPipeline& pipeline) override {
        if (armed_ && isFogPass_) {
            armed_ = false;
            injectedNativeError_ = true;
            // 无效枚举产生 GL_INVALID_ENUM。由雾阶段检查错误，夹具不读取或清除 GL 状态。
            glEnable(static_cast<GLenum>(-1));
            throw std::runtime_error("Injected analytic fog preparation failure before drawing");
        }
        OpenGLRenderContext::bindPipeline(pipeline);
    }

private:
    bool armed_ = false;
    bool isFogPass_ = false;
    bool injectedNativeError_ = false;
};

class FroxelFogFailureContext final : public FogIntegrationFailureContext {
public:
    unsigned countLiveFogImages() const { return glIsTexture(mediumName_) + glIsTexture(integratedName_); }

    std::unique_ptr<Texture2D> createTexture(const TextureDesc& desc, const TextureUpload2D* initialData) override {
        auto texture = OpenGLRenderContext::createTexture(desc, initialData);
        if (texture && (desc.debugName == "fog/medium" || desc.debugName == "fog/integrated")) {
            // 记录引擎实际创建的 GL 名称，在降预算的帧后检查名称是否已删除。
            GLint activeUnit = 0;
            GLint previous = 0;
            GLint name = 0;
            glGetIntegerv(GL_ACTIVE_TEXTURE, &activeUnit);
            glActiveTexture(GL_TEXTURE0);
            glGetIntegerv(GL_TEXTURE_BINDING_3D, &previous);
            bindTexture(0, texture.get(), TextureKind::ThreeD);
            glGetIntegerv(GL_TEXTURE_BINDING_3D, &name);
            glBindTexture(GL_TEXTURE_3D, static_cast<GLuint>(previous));
            glActiveTexture(static_cast<GLenum>(activeUnit));
            (desc.debugName == "fog/medium" ? mediumName_ : integratedName_) = static_cast<GLuint>(name);
        }
        return texture;
    }

private:
    GLuint mediumName_ = 0;
    GLuint integratedName_ = 0;
};

class DirectionalFogFailureContext final : public OpenGLRenderContext {
public:
    void skipAtlas(bool skip) { skip_ = skip; }
    bool atlasSkipped() const { return skipped_; }

    bool beginRendering(FrameBufferInfo& target) override {
        const auto* depth = target.depthStencilAttachment.texture;
        if (skip_ && depth && depth->desc().debugName == "shadow/directional-atlas:depth") {
            skipped_ = true;
            return false;
        }
        return OpenGLRenderContext::beginRendering(target);
    }

private:
    bool skip_ = false;
    bool skipped_ = false;
};

class WeightedTransparencyFailureContext final : public FullscreenFailureContext {
public:
    explicit WeightedTransparencyFailureContext(bool halfOnly) : halfOnly_(halfOnly) {}
    bool supportsColorAttachmentBlend(TextureFormat format) const override {
        return !(halfOnly_ && format == TextureFormat::RGBA32_Float) && OpenGLRenderContext::supportsColorAttachmentBlend(format);
    }
    bool beginRendering(FrameBufferInfo& target) override {
        const bool started = FullscreenFailureContext::beginRendering(target);
        if (started) target_ = &target;
        return started;
    }
    void endRendering() override {
        FullscreenFailureContext::endRendering();
        target_ = nullptr;
    }
    void bindPipeline(GraphicsPipeline& pipeline) override {
        if (halfOnly_ && target_) {
            for (const auto& blend : pipeline.rasterizationState.blendState.attachmentsBlendState) {
                if (!blend.blendState.enabled || blend.attachment >= target_->colorAttachments.size()) continue;
                const auto* texture = target_->colorAttachments[blend.attachment].texture;
                require(texture && supportsColorAttachmentBlend(texture->desc().format),
                    "sorted transparency tried to blend into a simulated non-blendable RGBA32F attachment");
            }
        }
        FullscreenFailureContext::bindPipeline(pipeline);
    }
private:
    bool halfOnly_;
    FrameBufferInfo* target_ = nullptr;
};

class FailingUpscaler final : public ExternalUpscaler {
public:
    explicit FailingUpscaler(unsigned& attempts) : attempts_(attempts) {}
    ExternalUpscaleResult dispatch(const ExternalUpscaleDispatch& input) override {
        require(input.reset, "retry would accumulate failed external history");
        // 厂商适配器可延迟到首次派发才创建内部特性。
        if (++attempts_ == 1) return ExternalUpscaleResult::InitializationFailed;
        return ExternalUpscaleResult::DispatchFailed;
    }
private:
    unsigned& attempts_;
};

class UpscalerFailureContext final : public OpenGLRenderContext {
public:
    UpscalerAvailability externalUpscalerAvailability(ExternalUpscalerKind) const override {
        return UpscalerAvailability::Available;
    }

    std::unique_ptr<ExternalUpscaler> createExternalUpscaler(ExternalUpscalerKind kind) override {
        require(kind == ExternalUpscalerKind::Fsr, "unexpected SDK request in failure fixture");
        if (++initializations == 1) return {};
        return std::make_unique<FailingUpscaler>(dispatches);
    }

    unsigned initializations = 0;
    unsigned dispatches = 0;
};

bool verifyExternalUpscaleErrors() {
    UpscalerFailureContext context;
    if (!context.supportsStorageImageFormat(TextureFormat::RGBA16_Float)) return false;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    renderer.resize(97, 61);
    auto scene = display_tests::createEdgeScene(assets);
    scene.historyKey = 1;
    Camera camera({0.f, 0.f, 3.f});
    RenderFrameOptions options;
    options.upscaler = UpscalerMode::Fsr;
    options.renderScale = .67f;
    options.display.enabled = true;
    // 模拟 SDK 返回错误，原生 TAA 和显示输出仍由渲染器在 GPU 上生成。
    for (const auto failure : {UpscalerFallback::ExternalInitializationFailed, UpscalerFallback::ExternalInitializationFailed,
        UpscalerFallback::ExternalDispatchFailed, UpscalerFallback::ExternalDispatchFailed}) {
        options.time += 1.f / 60.f;
        const auto frame = renderer.renderFrame(scene, camera, options);
        const auto historyStatus = context.initializations == 1 ? ViewHistoryStatus::FirstFrame : ViewHistoryStatus::Continuous;
        require(frame.requestedUpscaler == UpscalerMode::Fsr &&
            frame.requestedUpscalerAvailability == UpscalerAvailability::Available &&
            frame.appliedUpscaler == UpscalerMode::NativeTaa && frame.upscalerFallback == failure &&
            frame.viewHistoryStatus == historyStatus &&
            frame.nativeTaaApplied && frame.color && frame.sceneExtent == glm::ivec2(65, 41) &&
            frame.color->width() == 65 && frame.color->height() == 41 &&
            frame.displayColor && frame.displayColor->width() == 97 && frame.displayColor->height() == 61,
            "SDK error did not publish native TAA for the current frame");
        const auto hdr = readTexturePixel(context, *frame.color, 22, 14);
        require(std::abs(hdr.r - 3.f) < .01f, "SDK error published an unexpected HDR texture");
        std::cout << "Injected " << (context.initializations == 1 ? "factory: " : "dispatch: ")
            << upscalerFallbackText(failure) << " -> Native TAA, HDR r=" << hdr.r << '\n';
    }
    require(context.initializations == 2 && context.dispatches == 3, "SDK error fixture missed a retry");
    return true;
}

void verifySampledTextureUnits(OpenGLRenderContext& context) {
    struct HostTexture {
        GLuint texture = 0;
        GLuint sampler = 0;
        HostTexture() { glGenTextures(1, &texture); glGenSamplers(1, &sampler); }
        ~HostTexture() { glDeleteTextures(1, &texture); glDeleteSamplers(1, &sampler); }
    } host;
    require(host.texture && host.sampler, "could not allocate host texture and sampler");
    constexpr GLuint sampleSlot = 4;
    glSamplerParameteri(host.sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glSamplerParameteri(host.sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    const auto noop = [] {};
    compute_test::verifyComputeSampledTextures(context, "OpenGL", noop, noop, [&](const auto& dispatch) {
        glActiveTexture(GL_TEXTURE0 + sampleSlot);
        glBindTexture(GL_TEXTURE_2D, host.texture);
        glBindSampler(sampleSlot, host.sampler);
        glActiveTexture(GL_TEXTURE7);
        const bool completed = dispatch();
        GLint active = 0, texture = 0, sampler = 0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        glActiveTexture(GL_TEXTURE0 + sampleSlot);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        glGetIntegerv(GL_SAMPLER_BINDING, &sampler);
        require(active == GL_TEXTURE7 && static_cast<GLuint>(texture) == host.texture && static_cast<GLuint>(sampler) == host.sampler,
            "compute sampling did not restore the host active unit, texture and sampler");
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindSampler(sampleSlot, 0);
        glActiveTexture(GL_TEXTURE0);
        return completed;
    });
}

void verifyImageUnits(OpenGLRenderContext& context) {
    TextureDesc desc;
    desc.width = desc.height = 4;
    desc.mipLevels = 2;
    desc.format = TextureFormat::RGBA32_Float;
    desc.usage = TextureUsage::Storage | TextureUsage::Sampled;
    const auto host = context.createTexture(desc);
    require(host != nullptr, "host image binding fixture is unavailable");
    context.bindTexture2D(0, host.get());
    GLint name = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &name);
    require(name != 0, "host image binding name is invalid");
    compute_test::verifyStorageImageGraph(context, "OpenGL", [&] {
        glBindImageTexture(2, static_cast<GLuint>(name), 1, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F);
    }, [&] {
        GLint texture = 0, level = 0, layered = 0, layer = 0, access = 0, format = 0;
        glGetIntegeri_v(GL_IMAGE_BINDING_NAME, 2, &texture);
        glGetIntegeri_v(GL_IMAGE_BINDING_LEVEL, 2, &level);
        glGetIntegeri_v(GL_IMAGE_BINDING_LAYERED, 2, &layered);
        glGetIntegeri_v(GL_IMAGE_BINDING_LAYER, 2, &layer);
        glGetIntegeri_v(GL_IMAGE_BINDING_ACCESS, 2, &access);
        glGetIntegeri_v(GL_IMAGE_BINDING_FORMAT, 2, &format);
        require(texture == name && level == 1 && layered == GL_FALSE && layer == 0 && access == GL_READ_ONLY && format == GL_RGBA32F,
            "compute dispatch did not preserve the host image unit");
        glBindImageTexture(2, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_R8);
    }, [&](const Texture2D& texture, int x, int y) { return readTexturePixel(context, texture, x, y); });
    const auto noop = [] {};
    compute_test::verifyUploadedStorageMips(context, "OpenGL", noop, noop);
}

void verifyHostBindings(OpenGLRenderContext& context, const ComputePipeline& pipeline,
    const std::vector<ComputeBufferBinding>& bindings, BufferRange range) {
    struct HostBuffers {
        GLuint names[3]{};
        HostBuffers() { glGenBuffers(3, names); }
        ~HostBuffers() { glDeleteBuffers(3, names); }
    } host;
    for (const auto name : host.names) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, name);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(range.offset + 2 * range.byteSize), nullptr, GL_STATIC_DRAW);
    }
    glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 0, host.names[0], static_cast<GLintptr>(range.offset),
        static_cast<GLsizeiptr>(range.byteSize));
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, host.names[1]);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, host.names[2]);
    require(context.checkErrors("OpenGL host binding fixture"), "host SSBO bindings could not be created");

    const auto bindingsRestored = [&] {
        GLint names[3]{};
        GLint64 offset = 0, size = 0, baseSize = -1;
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 0, &names[0]);
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 3, &names[1]);
        glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING, &names[2]);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_START, 0, &offset);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_SIZE, 0, &size);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_SIZE, 3, &baseSize);
        return static_cast<GLuint>(names[0]) == host.names[0] && static_cast<GLuint>(names[1]) == host.names[1] &&
            static_cast<GLuint>(names[2]) == host.names[2] && offset == static_cast<GLint64>(range.offset) &&
            size == static_cast<GLint64>(range.byteSize) && baseSize == 0;
    };
    require(bindingsRestored(), "host SSBO binding fixture could not be queried");

    // 模拟驱动在应用新绑定后、派发前报告错误，验证此时也会恢复宿主状态。
    static const auto realGetError = glad_glGetError;
    static unsigned errorChecks = 0;
    errorChecks = 0;
    glad_glGetError = []() -> GLenum {
        const auto error = realGetError();
        return ++errorChecks == 2 && error == GL_NO_ERROR ? GL_INVALID_OPERATION : error;
    };
    const bool dispatched = context.dispatch(pipeline, bindings, {3, 1, 1});
    glad_glGetError = realGetError;
    require(!dispatched && bindingsRestored(), "failed compute bindings did not preserve the host SSBO state");

    const char* source = "#version 430 core\nlayout(local_size_x = 1) in;\nvoid main() {}\n";
    const auto pending = glCreateShaderProgramv(GL_COMPUTE_SHADER, 1, &source);
    GLint linked = GL_FALSE;
    if (pending) glGetProgramiv(pending, GL_LINK_STATUS, &linked);
    if (!linked && pending) glDeleteProgram(pending);
    require(linked != GL_FALSE, "host program fixture could not be linked");
    glUseProgram(pending);
    glDeleteProgram(pending);
    const bool dispatchedWithPendingProgram = context.dispatch(pipeline, bindings, {3, 1, 1});
    GLint current = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &current);
    glUseProgram(0);
    require(!dispatchedWithPendingProgram && static_cast<GLuint>(current) == pending && bindingsRestored(),
        "compute dispatch changed a host program pending deletion");

    require(context.dispatch(pipeline, bindings, {3, 1, 1}) && bindingsRestored(),
        "successful dispatch did not preserve the host SSBO state");
}

void verifyStorageBuffer(OpenGLRenderContext& context, const ComputeCapabilities& capabilities) {
    const auto dispatchEntryPoint = glad_glDispatchCompute;
    glad_glDispatchCompute = nullptr;
    const bool reportsUnavailable = !context.computeCapabilities() && !context.createComputePipeline(compute_test::transformPipeline());
    glad_glDispatchCompute = dispatchEntryPoint;
    require(reportsUnavailable, "missing compute entry point did not disable compute capability");

    const auto noop = [] {};
    struct IndirectHostState {
        GLuint vao = 0;
        GLuint buffer = 0;
        IndirectHostState() { glGenVertexArrays(1, &vao); glGenBuffers(1, &buffer); }
        ~IndirectHostState() { glDeleteVertexArrays(1, &vao); glDeleteBuffers(1, &buffer); }
    } host;
    require(host.vao && host.buffer, "indirect draw host bindings could not be allocated");
    compute_test::verifyComputeIndirectDraw(context, capabilities, "OpenGL", [&] {
            glBindVertexArray(host.vao);
            glBindBuffer(GL_DRAW_INDIRECT_BUFFER, host.buffer);
        }, [&] {
            GLint vao = 0, buffer = 0;
            glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
            glGetIntegerv(GL_DRAW_INDIRECT_BUFFER_BINDING, &buffer);
            require(static_cast<GLuint>(vao) == host.vao && static_cast<GLuint>(buffer) == host.buffer,
                "indirect draw did not preserve the host array and command buffer bindings");
            glBindVertexArray(0);
            glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
        },
        [&](const Texture2D& texture, int x, int y) { return readTexturePixel(context, texture, x, y); });
    GLint currentProgram = -1;
    glGetIntegerv(GL_CURRENT_PROGRAM, &currentProgram);
    require(currentProgram == 0, "destroyed graphics program remained bound before compute dispatch");
    compute_test::verifyComputeFilePipeline(context, "OpenGL", noop, noop);
    if (context.maxFragmentStorageBuffers()) {
        struct HostStorage {
            GLuint names[2]{};
            HostStorage() { glGenBuffers(2, names); }
            ~HostStorage() { glDeleteBuffers(2, names); }
        } host;
        const auto alignment = static_cast<GLintptr>(capabilities.storageBufferOffsetAlignment);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, host.names[0]);
        glBufferData(GL_SHADER_STORAGE_BUFFER, alignment + 16, nullptr, GL_STATIC_DRAW);
        glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 3, host.names[0], alignment, 16);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, host.names[1]);
        compute_test::verifyComputeFragmentStorage(context, capabilities, "OpenGL", noop, noop,
            [&](const Texture2D& texture, int x, int y) { return readTexturePixel(context, texture, x, y); });
        GLint indexed = 0, generic = 0;
        GLint64 offset = 0, bytes = 0;
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 3, &indexed);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_START, 3, &offset);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_SIZE, 3, &bytes);
        glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING, &generic);
        require(static_cast<GLuint>(indexed) == host.names[0] && offset == alignment && bytes == 16 &&
            static_cast<GLuint>(generic) == host.names[1], "fragment storage did not restore the host bindings");
    }
    compute_test::verifyStorageSequence(context, capabilities, "OpenGL", noop, noop,
        [&](const auto& pipeline, const auto& bindings, BufferRange range) {
            verifyHostBindings(context, pipeline, bindings, range);
        });
}
}

int main(int argc, char** argv) {
    if (!gpu_test::validArguments(gpu_test::Suite::Compute, argc, argv)) {
        std::cerr << "Invalid GPU test arguments\n";
        return 2;
    }
    if (!glfwInit()) return 1;
    const std::string_view testMode = argc == 2 ? argv[1] : "";
    const bool rasterOnly = testMode == "--verify-luminance-raster";
    const bool exposureRaster = testMode == "--verify-auto-exposure-raster";
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    const bool fixedLights = testMode == "--verify-forward-plus-raster";
    const bool hierarchyRaster = testMode == "--verify-hi-z-raster";
    const bool reflectionRaster = testMode == "--verify-ssr-trace-raster";
    const bool gtao = testMode == "--verify-gtao";
    const bool transmission = testMode == "--verify-transmission";
    const bool analyticFog = testMode == "--verify-analytic-fog";
    const bool rasterFroxelFog = testMode == "--verify-froxel-fog-raster";
    const bool weightedHalf = testMode == "--verify-weighted-transparency-half";
    const bool weightedRaster = testMode == "--verify-weighted-transparency" || weightedHalf;
    const bool weightedTransparency = weightedRaster || testMode == "--verify-weighted-transparency-gl43";
    const bool graphicsOnly = testMode == "--verify-shader-includes" || testMode == "--verify-shader-layout" ||
        testMode == "--verify-ibl-cache" || testMode == "--verify-opaque-color" || testMode == "--verify-ssao" ||
        testMode == "--verify-filmic" || testMode == "--verify-scene-grade-atlas" || testMode == "--verify-optics" ||
        testMode == "--verify-volume-profiles" ||
        fixedLights || hierarchyRaster || reflectionRaster || gtao || transmission || analyticFog || rasterFroxelFog || weightedRaster;
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, rasterOnly || exposureRaster || graphicsOnly ? 2 : 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    std::unique_ptr<GLFWwindow, decltype(&glfwDestroyWindow)> window(
        glfwCreateWindow(32, 32, "OpenGL compute regression", nullptr, nullptr), glfwDestroyWindow);
    if (!window) {
        std::cout << "Requested OpenGL context unavailable\n";
        glfwTerminate();
        return 77;
    }
    glfwMakeContextCurrent(window.get());
    Logger::Initialize("logs/compute-regression", false);
    int result = 0;
    unsigned debugErrors = 0;
    unsigned expectedDebugErrors = 0;
    bool debugCallbackInstalled = false;
    try {
        require(gladLoadGLLoader(reinterpret_cast<GLADloadproc>(glfwGetProcAddress)) != 0, "OpenGL entry points unavailable");
        if (glDebugMessageCallback) {
            glEnable(GL_DEBUG_OUTPUT);
            glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
            glDebugMessageCallback([](GLenum, GLenum type, GLuint, GLenum severity, GLsizei, const GLchar* message, const void* user) {
                if (type != GL_DEBUG_TYPE_ERROR && severity != GL_DEBUG_SEVERITY_HIGH) return;
                ++*static_cast<unsigned*>(const_cast<void*>(user));
                Logger::Error(std::string("OpenGL compute debug: ") + message);
            }, &debugErrors);
            debugCallbackInstalled = true;
        }
        OpenGLRenderContext context;
        if (testMode == "--verify-upscaler-errors") {
            result = verifyExternalUpscaleErrors() ? 0 : 77;
        } else if (testMode == "--verify-transparent-fog") {
            TransparentFogOpenGLContext fogContext;
            const auto noop = [] {};
            const bool volumeAvailable = fogContext.computeCapabilities() &&
                fogContext.supportsStorageImageFormat(TextureFormat::RGBA16_Float, TextureKind::ThreeD);
            volume_test::verifyTransparentFog(fogContext, "OpenGL", noop, noop,
                [&](const Texture2D& texture) { return readTexturePixels(fogContext, texture); }, volumeAvailable,
                [&] { fogContext.rejectNextFogMedium(); });
            require(!volumeAvailable || fogContext.rejectedMedium(), "OpenGL did not reject the second fog slot");
        } else if (testMode == "--verify-froxel-history") {
            FogIntegrationFailureContext fogContext;
            const auto caps = fogContext.computeCapabilities();
            if (caps && caps->maxStorageImagesPerStage >= 3 && caps->maxStorageImageBindings >= 4 &&
                fogContext.supportsStorageImageFormat(TextureFormat::RGBA16_Float, TextureKind::ThreeD)) {
                const auto noop = [] {};
                volume_test::verifyFroxelHistory(fogContext, "OpenGL", noop, noop,
                    [&](const Texture2D& texture) { return readTexturePixels(fogContext, texture); },
                    [&] { fogContext.failNextFogHistory(); }, [&] { fogContext.rejectNextFilteredRead(); });
                require(fogContext.filteredReadRejected() && fogContext.historySampleRequests() == 0,
                    "fog history requested sampling or did not exercise the filtered storage fallback");
            } else result = 77;
        } else if (testMode == "--verify-local-light-fog") {
            ClusterFailureContext fogContext;
            const auto caps = fogContext.computeCapabilities();
            if (caps && caps->maxStorageBuffersPerStage >= 9 && caps->maxStorageBufferBindings >= 12 &&
                fogContext.supportsStorageImageFormat(TextureFormat::RGBA16_Float, TextureKind::ThreeD)) {
                const auto noop = [] {};
                volume_test::verifyFroxelLocalLighting(fogContext, "OpenGL", noop, noop,
                    [&](const Texture2D& texture) { return readTexturePixels(fogContext, texture); },
                    [&] { fogContext.rejectNextFill(); });
                if (caps->maxSampledTextureBindings > 12 && caps->maxSampledTexturesPerStage >= 2)
                    volume_test::verifyFroxelLocalShadows(fogContext, "OpenGL", noop, noop,
                        [&](const Texture2D& texture) { return readTexturePixels(fogContext, texture); },
                        [&](bool reject) { fogContext.rejectExtraShadowTile(reject); }, [&] { fogContext.failNextIntegration(); });
                volume_test::verifyFogKeepsSurfaceClusters(fogContext, "OpenGL", noop, noop,
                    [&](const Texture2D& texture) { return readTexturePixels(fogContext, texture); });
            } else result = 77;
        } else if (testMode == "--verify-directional-fog") {
            if (context.supportsStorageImageFormat(TextureFormat::RGBA16_Float, TextureKind::ThreeD)) {
                DirectionalFogFailureContext fogContext;
                const auto noop = [] {};
                volume_test::verifyFroxelDirectionalLighting(fogContext, "OpenGL", noop, noop,
                    [&](const Texture2D& texture) { return readTexturePixels(fogContext, texture); },
                    [&](bool skip) { fogContext.skipAtlas(skip); });
                require(fogContext.atlasSkipped(), "directional fog regression did not skip the atlas write");
            } else result = 77;
        } else if (rasterFroxelFog || testMode == "--verify-froxel-fog") {
            FroxelFogFailureContext fogContext;
            const auto noop = [] {};
            volume_test::verifyFroxelFog(fogContext, rasterFroxelFog ? "OpenGL 4.2" : "OpenGL", noop, noop,
                [&](const Texture2D& texture) { return readTexturePixels(fogContext, texture); },
                [&] { fogContext.failNextIntegration(); }, [&] { return fogContext.countLiveFogImages(); });
            if (rasterFroxelFog)
                volume_test::verifyTransparentFog(fogContext, "OpenGL 4.2", noop, noop,
                    [&](const Texture2D& texture) { return readTexturePixels(fogContext, texture); }, false);
        } else if (analyticFog) {
            AnalyticFogFailureContext fogContext;
            const auto noop = [] {};
            volume_test::verifyAnalyticFog(fogContext, "OpenGL", noop, noop,
                [&](const Texture2D& texture) { return readTexturePixels(fogContext, texture); },
                [&] { fogContext.failNextFogPreparation(); });
            require(fogContext.injectedNativeError(), "analytic fog regression did not inject the native error");
            if (debugCallbackInstalled) expectedDebugErrors = 1;
        } else if (weightedTransparency) {
            WeightedTransparencyFailureContext weightedContext(weightedHalf);
            const auto noop = [] {};
            surface_test::verifyWeightedTransparency(weightedContext, weightedRaster ? "OpenGL 4.2" : "OpenGL 4.3", noop, noop,
                [&](const Texture2D& texture) { return readTexturePixels(weightedContext, texture); },
                [&] { weightedContext.rejectNextTarget("scene/weighted-accumulation:color0"); },
                [&] { weightedContext.failNextDraw("scene/hdr:color0", 2); }, weightedHalf);
        } else if (transmission) {
            FullscreenFailureContext glassContext;
            const auto noop = [] {};
            surface_test::verifySceneTransmission(glassContext, "OpenGL 4.2", noop, noop,
                [&](const Texture2D& texture) { return readTexturePixels(glassContext, texture); },
                [&] { glassContext.rejectNextTarget("scene/transmission-input:color0"); });
        } else if (reflectionRaster || testMode == "--verify-ssr-trace") {
            if (reflectionRaster || context.supportsStorageImageFormat(TextureFormat::RGBA32_Float)) {
                NearestStorageTextureContext reflectionContext;
                std::uint64_t draws = 0;
                surface_test::verifyScreenSpaceReflection(reflectionContext, "OpenGL", !reflectionRaster,
                    [&] { reflectionContext.beginDrawStatistics(); },
                    [&] { draws = reflectionContext.endDrawStatistics().calls; },
                    [&](const Texture2D& texture) { return readTexturePixels(reflectionContext, texture); },
                    [&] { reflectionContext.failNextDraw("scene/ssr-composite:color0"); },
                    [&] { reflectionContext.rejectNextTarget("scene/ssr-terms:color0"); },
                    [&] { reflectionContext.failNextDraw("scene/hdr:color0", 1); },
                    [&] { reflectionContext.failNextDraw("scene/ssr-count-tiles"); }, &draws);
                if (!reflectionRaster) {
                    require(reflectionContext.nearestTextures() >= 2, "SSR did not allocate both nearest-only hierarchies");
                    std::cout << "OpenGL SSR used both RGBA32F hierarchies with nearest-only filtering\n";
                }
            } else result = 77;
        } else if (hierarchyRaster || testMode == "--verify-hi-z") {
            if (hierarchyRaster || context.supportsStorageImageFormat(TextureFormat::RGBA32_Float)) {
                DepthHierarchyFailureContext hierarchyContext;
                const auto noop = [] {};
                surface_test::verifyDepthHierarchy(hierarchyContext, "OpenGL", !hierarchyRaster, noop, noop,
                    [&](const Texture2D& texture) { return readTexturePixels(hierarchyContext, texture); },
                    [&] { hierarchyContext.failNextReduction(); });
            } else result = 77;
        } else if (gtao || testMode == "--verify-ssao") {
            FullscreenFailureContext aoContext;
            const auto noop = [] {};
            surface_test::verifyScreenSpaceAo(aoContext, "OpenGL", noop, noop,
                [&](const Texture2D& texture) { return readTexturePixels(aoContext, texture); },
                [&] { aoContext.failNextDraw("scene/ssao-bilateral:color0"); },
                gtao ? ScreenSpaceAoAlgorithm::Gtao : ScreenSpaceAoAlgorithm::Ssao);
        } else if (testMode == "--verify-opaque-color") {
            FullscreenFailureContext copyContext;
            const auto noop = [] {};
            surface_test::verifyOpaqueColor(copyContext, "OpenGL", noop, noop,
                [&](const Texture2D& texture) { return readTexturePixels(copyContext, texture); },
                [&] { copyContext.rejectNextCopy(); }, [&] { copyContext.failNextDraw("scene/opaque-color:color0"); });
        } else if (testMode == "--verify-ibl-cache") {
            const auto noop = [] {};
            shader_test::verifyIblCache(context, "OpenGL", noop, noop,
                [&](const Texture2D& texture, int x, int y) { return readTexturePixel(context, texture, x, y); });
        } else if (fixedLights || testMode == "--verify-forward-plus") {
            if (fixedLights || (context.computeCapabilities() && context.maxFragmentStorageBuffers() >= 4)) {
                ClusterFailureContext clusterContext;
                const auto noop = [] {};
                compute_test::verifyForwardPlus(clusterContext, "OpenGL", !fixedLights, noop, noop,
                    [&](const Texture2D& texture) { return readTexturePixels(clusterContext, texture); },
                    [&] { clusterContext.rejectNextFill(); }, [&] { clusterContext.rejectNextIndexTransition(); },
                    [&](bool reject) { return clusterContext.rejectExtraShadowTile(reject); });
            } else result = 77;
        } else if (testMode == "--verify-cluster-list") {
            if (context.computeCapabilities()) {
                const auto noop = [] {};
                ClusterFailureContext clusterContext;
                compute_test::verifyClusterLightLists(clusterContext, "OpenGL", noop, noop,
                    [&] { clusterContext.rejectNextFill(); });
            } else {
                result = 77;
            }
        } else if (testMode == "--verify-shader-layout") {
            shader_test::verifyProgramLayout(context, "OpenGL");
            shader_test::verifyVariantPruning(context);
            const auto noop = [] {};
            shader_test::verifyVertexInputArray(context, "OpenGL", noop, noop,
                [&](const Texture2D& texture, int x, int y) { return readTexturePixel(context, texture, x, y); });
            shader_test::verifyBlockDrawBindings(context, "OpenGL", noop, noop,
                [&](const Texture2D& texture, int x, int y) { return readTexturePixel(context, texture, x, y); });
        } else if (testMode == "--verify-shader-includes") {
            const auto noop = [] {};
            shader_test::verifyIncludes(context, "OpenGL", noop, noop,
                [&](const Texture2D& texture, int x, int y) { return readTexturePixel(context, texture, x, y); });
        } else if (testMode == "--verify-volume-profiles") {
            const auto noop = [] {};
            volume_test::verifyProfileRendering(context, "OpenGL", noop, noop,
                [&](const Texture2D& texture, int x, int y) { return readTexturePixel(context, texture, x, y); });
        } else if (testMode == "--verify-optics") {
            const auto noop = [] {};
            compute_test::DoFTestContext<OpenGLRenderContext> opticsContext;
            compute_test::verifyDepthOfFieldAndLens(opticsContext, "OpenGL", noop, noop,
                [&](const Texture2D& texture) { return readTexturePixels(opticsContext, texture); });
        } else if (testMode == "--verify-scene-grade-atlas" || testMode == "--verify-scene-grade") {
            const auto noop = [] {};
            compute_test::verifySceneGrade(context, "OpenGL", noop, noop,
                [&](const Texture2D& texture, int x, int y) { return readTexturePixel(context, texture, x, y); });
        } else if (testMode == "--verify-filmic") {
            const auto noop = [] {};
            compute_test::verifyFilmicCurve(context, "OpenGL", noop, noop,
                [&](const Texture2D& texture, int x, int y) { return readTexturePixel(context, texture, x, y); });
        } else if (testMode == "--verify-auto-exposure" || exposureRaster) {
            const auto dispatch = glad_glDispatchCompute;
            if (exposureRaster) glad_glDispatchCompute = nullptr;
            compute_test::ExposureTestContext<OpenGLRenderContext> exposureContext;
            const bool histogram = exposureContext.supportsStorageImageFormat(TextureFormat::RGBA32_Float);
            require(!exposureRaster || !histogram, "OpenGL raster exposure test enabled Compute");
            const auto noop = [] {};
            compute_test::verifyAutoExposure(exposureContext, histogram ? "OpenGL histogram" : "OpenGL raster",
                histogram, noop, noop, [&](const Texture2D& texture, int x, int y) { return readTexturePixel(exposureContext, texture, x, y); });
            glad_glDispatchCompute = dispatch;
        } else if (rasterOnly || testMode == "--verify-luminance") {
            const auto device = context.deviceInfo();
            require(device.has_value(), "OpenGL luminance test has no device information");
            const auto dispatch = glad_glDispatchCompute;
            if (rasterOnly) glad_glDispatchCompute = nullptr;
            std::cout << "OpenGL luminance context " << device->apiMajor << '.' << device->apiMinor
                << ", compute=" << (context.computeCapabilities() ? "available" : "unavailable") << '\n';
            if (rasterOnly || context.supportsStorageImageFormat(TextureFormat::RGBA32_Float)) {
                const auto noop = [] {};
                compute_test::verifyLuminanceMeter(context, "OpenGL", !rasterOnly, noop, noop,
                    [&](const Texture2D& texture, int x, int y) { return readTexturePixel(context, texture, x, y); });
            } else {
                std::cout << "OpenGL histogram storage image format is unavailable\n";
                result = 77;
            }
            glad_glDispatchCompute = dispatch;
        } else if (testMode == "--verify-storage-volume") {
            if (context.supportsStorageImageFormat(TextureFormat::RGBA32_Float, TextureKind::ThreeD)) {
                const auto noop = [] {};
                compute_test::verifyStorageVolume(context, "OpenGL", noop, noop,
                    [&](const Texture2D& texture) { return readTexturePixels(context, texture); });
            } else {
                std::cout << "OpenGL RGBA32F 3D storage images are unavailable\n";
                result = 77;
            }
        } else if (testMode == "--verify-compute-sampled") {
            const auto capabilities = context.computeCapabilities();
            if (capabilities && capabilities->maxSampledTexturesPerStage >= 2 &&
                context.supportsStorageImageFormat(TextureFormat::RGBA32_Float)) verifySampledTextureUnits(context);
            else result = 77;
        } else if (testMode == "--verify-storage-image") {
            if (context.supportsStorageImageFormat(TextureFormat::RGBA32_Float)) verifyImageUnits(context);
            else {
                std::cout << "OpenGL RGBA32F storage images are unavailable\n";
                result = 77;
            }
        } else if (argc != 1) {
            throw std::runtime_error("unhandled compute test mode");
        } else if (const auto capabilities = context.computeCapabilities()) {
            verifyStorageBuffer(context, *capabilities);
        } else {
            std::cout << "OpenGL compute pipeline capability unavailable\n";
            result = 77;
        }
        require(debugErrors == expectedDebugErrors, "unexpected OpenGL debug error count in compute regression");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    if (debugCallbackInstalled) glDebugMessageCallback(nullptr, nullptr);
    Logger::Shutdown();
    window.reset();
    glfwTerminate();
    return result;
}
