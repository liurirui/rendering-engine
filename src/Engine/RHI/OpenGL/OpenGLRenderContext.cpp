#include "OpenGLRenderContext.h"
#include "OpenGLErrors.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <glad.h>
#include<Base/Logger.h>
#include <RHI/Shader.h>
#include<iostream>
#include <limits>
#include <stdexcept>
#include<string>


NAMESPACE_START

namespace {
class ScopedQueryBufferUnbinding {
public:
    explicit ScopedQueryBufferUnbinding(bool supported) {
        // 查询输出写入 CPU 内存。绑定缓冲区时，OpenGL 会把结果指针解释为偏移。
        if (supported) glGetIntegerv(GL_QUERY_BUFFER_BINDING, &previous_);
        if (previous_) glBindBuffer(GL_QUERY_BUFFER, 0);
    }
    ~ScopedQueryBufferUnbinding() {
        if (previous_) glBindBuffer(GL_QUERY_BUFFER, static_cast<GLuint>(previous_));
    }
private:
    GLint previous_ = 0;
};

class OpenGLFrameGpuTimer final : public FrameGpuTimer {
public:
    OpenGLFrameGpuTimer(GLint counterBits, bool queryBuffers) : counterBits_(counterBits), queryBuffers_(queryBuffers) {
        glGenQueries(static_cast<GLsizei>(queries_.size()), queries_.data());
    }
    ~OpenGLFrameGpuTimer() override { glDeleteQueries(static_cast<GLsizei>(queries_.size()), queries_.data()); }
    bool isValid() const { return std::find(queries_.begin(), queries_.end(), 0) == queries_.end(); }

    bool begin(std::uint64_t tag) override {
        if (active_ || pendingCount_ == pending_.size()) return false;
        const auto slot = writeSlot();
        pending_[slot].tag = tag;
        glQueryCounter(queries_[2 * slot], GL_TIMESTAMP);
        active_ = true;
        return true;
    }

    void end(bool keepSample) override {
        if (!active_) return;
        const auto slot = writeSlot();
        glQueryCounter(queries_[2 * slot + 1], GL_TIMESTAMP);
        pending_[slot].keep = keepSample;
        ++pendingCount_;
        active_ = false;
    }

    std::optional<FrameGpuTime> poll() override {
        if (pendingCount_ == 0) return std::nullopt;
        const ScopedQueryBufferUnbinding clientMemory(queryBuffers_);
        while (pendingCount_) {
            const auto endQuery = queries_[2 * readSlot_ + 1];
            GLint available = GL_FALSE;
            glGetQueryObjectiv(endQuery, GL_QUERY_RESULT_AVAILABLE, &available);
            if (!available) return std::nullopt;
            const auto entry = pending_[readSlot_];
            const auto startQuery = queries_[2 * readSlot_];
            readSlot_ = (readSlot_ + 1) % pending_.size();
            --pendingCount_;
            if (!entry.keep) continue;

            // 同类查询按提交顺序完成，结束时间戳就绪时开始时间戳也已就绪。
            GLuint64 start = 0, end = 0;
            glGetQueryObjectui64v(startQuery, GL_QUERY_RESULT, &start);
            glGetQueryObjectui64v(endQuery, GL_QUERY_RESULT, &end);
            auto ticks = end - start;
            if (counterBits_ < 64) ticks &= (GLuint64{1} << counterBits_) - 1;
            return FrameGpuTime{entry.tag, ticks / 1.0e6};
        }
        return std::nullopt;
    }

private:
    struct PendingMeasurement {
        std::uint64_t tag;
        bool keep;
    };
    std::size_t writeSlot() const { return (readSlot_ + pendingCount_) % pending_.size(); }
    static constexpr std::size_t capacity = 4;
    GLint counterBits_;
    bool queryBuffers_;
    std::array<GLuint, capacity * 2> queries_{};
    std::array<PendingMeasurement, capacity> pending_{};
    std::size_t readSlot_ = 0;
    std::size_t pendingCount_ = 0;
    bool active_ = false;
};

class OpenGLFramebuffer final : public FramebufferResource {
public:
    explicit OpenGLFramebuffer(const OpenGLRenderContext& owner) : context(owner) {}
    ~OpenGLFramebuffer() override { if (name) glDeleteFramebuffers(1, &name); }

    const OpenGLRenderContext& context;
    GLuint name = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t samples = 1;
    std::array<GLenum, 8> drawBuffers{};
};

GLenum attachmentTarget(const TextureDesc& desc, const TextureSubresource& view) {
    if (desc.kind == TextureKind::ThreeD) return 0;
    if (view.mipLevel >= textureMipCount(desc)) return 0;
    if (desc.kind == TextureKind::Cube) {
        return view.layer < 6 ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + view.layer : 0;
    }
    return view.layer == 0 ? (desc.samples > 1 ? GL_RENDERBUFFER : GL_TEXTURE_2D) : 0;
}

void attachImage(GLenum slot, GLenum target, GLuint image, GLuint mip) {
    if (target == GL_RENDERBUFFER) glFramebufferRenderbuffer(GL_FRAMEBUFFER, slot, target, image);
    else glFramebufferTexture2D(GL_FRAMEBUFFER, slot, target, image, mip);
}

bool addExtent(OpenGLFramebuffer& frame, const TextureDesc& desc, const TextureSubresource& view) {
    const auto width = mipExtent(desc.width, view.mipLevel);
    const auto height = mipExtent(desc.height, view.mipLevel);
    if (!frame.width) {
        frame.width = width;
        frame.height = height;
        frame.samples = desc.samples;
    }
    return width == frame.width && height == frame.height && desc.samples == frame.samples;
}

void setEnabled(GLenum capability, bool enabled) {
    if (enabled) glEnable(capability);
    else glDisable(capability);
}

bool hasOpenGLExtension(const char* name) {
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; ++i) {
        const auto* extension = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, i));
        if (extension && std::strcmp(extension, name) == 0) return true;
    }
    return false;
}

std::optional<ComputeWorkGroupLimits> queryComputeWorkGroupLimits(GLint major, GLint minor) {
    const bool coreCompute = major > 4 || (major == 4 && minor >= 3);
    if (!coreCompute && !hasOpenGLExtension("GL_ARB_compute_shader")) return std::nullopt;

    ComputeWorkGroupLimits limits;
    for (GLuint axis = 0; axis < limits.maxGroupCount.size(); ++axis) {
        GLint count = 0, size = 0;
        glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, axis, &count);
        glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_SIZE, axis, &size);
        limits.maxGroupCount[axis] = static_cast<std::uint32_t>(count);
        limits.maxGroupSize[axis] = static_cast<std::uint32_t>(size);
    }
    GLint invocations = 0;
    glGetIntegerv(GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, &invocations);
    limits.maxInvocationsPerGroup = static_cast<std::uint32_t>(invocations);
    return limits;
}
} // 匿名命名空间结束

std::unique_ptr<FrameGpuTimer> OpenGLRenderContext::createFrameGpuTimer() {
    if (!glQueryCounter || !glGetQueryObjectui64v) return {};
    GLint bits = 0;
    glGetQueryiv(GL_TIMESTAMP, GL_QUERY_COUNTER_BITS, &bits);
    if (bits <= 0) return {};
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    const bool queryBuffers = major > 4 || (major == 4 && minor >= 4) ||
        hasOpenGLExtension("GL_ARB_query_buffer_object") || hasOpenGLExtension("GL_AMD_query_buffer_object");
    auto timer = std::make_unique<OpenGLFrameGpuTimer>(bits, queryBuffers);
    if (!timer->isValid()) return {};
    return timer;
}

std::optional<RenderDeviceInfo> OpenGLRenderContext::deviceInfo() const {
    if (!GLAD_GL_VERSION_3_0) return std::nullopt;
    const auto* renderer = glGetString(GL_RENDERER);
    const auto* version = glGetString(GL_VERSION);
    if (!renderer || !version) return std::nullopt;
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    GLint textureDimension = 0, colorAttachments = 0, drawBuffers = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &textureDimension);
    glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS, &colorAttachments);
    glGetIntegerv(GL_MAX_DRAW_BUFFERS, &drawBuffers);
    // 若驱动在版本号后附加说明，GL_VERSION 会保留该后缀。
    return RenderDeviceInfo{reinterpret_cast<const char*>(renderer), static_cast<std::uint32_t>(major),
        static_cast<std::uint32_t>(minor), reinterpret_cast<const char*>(version),
        static_cast<std::uint32_t>(textureDimension), static_cast<std::uint32_t>((std::min)(colorAttachments, drawBuffers)),
        queryComputeWorkGroupLimits(major, minor), glColorMaski != nullptr};
}

std::optional<ComputeCapabilities> OpenGLRenderContext::computeCapabilities() const {
    if (!glDispatchCompute || !glMemoryBarrier || !glBindBufferRange || !glBindBufferBase || !glGetIntegeri_v ||
        !glGetInteger64i_v || !glGetProgramInterfaceiv || !glGetProgramResourceiv || !glGetBufferSubData ||
        !glGetInteger64v) return std::nullopt;
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    const bool core = major > 4 || (major == 4 && minor >= 3);
    if (!core && !(hasOpenGLExtension("GL_ARB_compute_shader") && hasOpenGLExtension("GL_ARB_shader_storage_buffer_object") &&
        hasOpenGLExtension("GL_ARB_program_interface_query"))) return std::nullopt;
    const auto limits = queryComputeWorkGroupLimits(major, minor);
    if (!limits || !limits->maxInvocationsPerGroup) return std::nullopt;
    GLint bindings = 0, blocks = 0, alignment = 0;
    GLint64 bufferRange = 0;
    glGetIntegerv(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, &bindings);
    glGetIntegerv(GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS, &blocks);
    glGetIntegerv(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, &alignment);
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &bufferRange);
    if (bindings <= 0 || blocks <= 0 || alignment <= 0 || bufferRange <= 0) return std::nullopt;
    GLint imageBindings = 0, imageSlots = 0, resources = blocks;
    if (core) {
        glGetIntegerv(GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES, &resources);
        if (glBindImageTexture && glGetUniformiv && glGetInternalformativ) {
            glGetIntegerv(GL_MAX_IMAGE_UNITS, &imageBindings);
            glGetIntegerv(GL_MAX_COMPUTE_IMAGE_UNIFORMS, &imageSlots);
        }
    }
    GLint sampleBindings = 0, sampleSlots = 0;
    if (glBindSampler && glGetUniformiv) {
        glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &sampleBindings);
        glGetIntegerv(GL_MAX_COMPUTE_TEXTURE_IMAGE_UNITS, &sampleSlots);
    }
    if (resources <= 0 || imageBindings < 0 || imageSlots < 0 || sampleBindings < 0 || sampleSlots < 0) return std::nullopt;
    return ComputeCapabilities{*limits, static_cast<std::uint32_t>(bindings), static_cast<std::uint32_t>(blocks),
        static_cast<std::uint64_t>(bufferRange), static_cast<std::uint64_t>(alignment),
        static_cast<std::uint32_t>(imageBindings), static_cast<std::uint32_t>(imageSlots), static_cast<std::uint32_t>(resources),
        static_cast<std::uint32_t>(sampleBindings), static_cast<std::uint32_t>(sampleSlots)};
}

bool OpenGLRenderContext::checkErrors(const char* operation) {
    const bool nativeSucceeded = checkOpenGLErrors(operation);
    const bool parameterUploadFailed = drawParameterUploadFailed_;
    drawParameterUploadFailed_ = false;
    return nativeSucceeded && !parameterUploadFailed;
}

std::uint32_t OpenGLRenderContext::maxFragmentStorageBuffers() const {
    if (!computeCapabilities() || !glGetProgramResourceName) return 0;
    GLint blocks = 0;
    glGetIntegerv(GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS, &blocks);
    return static_cast<std::uint32_t>((std::max)(blocks, 0));
}

std::size_t OpenGLRenderContext::maxUniformBlockBytes() const {
    GLint bytes = 0;
    glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &bytes);
    return static_cast<std::size_t>((std::max)(bytes, 0));
}

bool OpenGLRenderContext::prepareFramebuffer(FrameBufferInfo& fbo) {
    if (fbo.resource) {
        const auto* existing = dynamic_cast<const OpenGLFramebuffer*>(fbo.resource.get());
        return existing && &existing->context == this;
    }

    std::unique_ptr<OpenGLFramebuffer> frame(new OpenGLFramebuffer(*this));
    std::array<GLuint, 8> colorTextures{};
    auto& drawBuffers = frame->drawBuffers;
    std::array<GLenum, 8> colorTargets{};
    const auto colorCount = fbo.colorAttachments.size();
    if (colorCount > drawBuffers.size() || (colorCount == 0 && !fbo.depthStencilAttachment.texture)) {
        Logger::Error("Invalid OpenGL framebuffer attachment count.");
        return false;
    }

    for (std::size_t i = 0; i < colorCount; ++i) {
        const auto& attachment = fbo.colorAttachments[i];
        colorTextures[i] = textureName(attachment.texture, TextureUsage::ColorAttachment);
        if (colorTextures[i]) colorTargets[i] = attachmentTarget(attachment.texture->desc(), attachment.subresource);
        if (attachment.attachment != i || !colorTargets[i] || !addExtent(*frame, attachment.texture->desc(), attachment.subresource)) {
            Logger::Error("Invalid OpenGL framebuffer color attachment. index=" + std::to_string(i));
            return false;
        }
        drawBuffers[i] = GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(i);
    }

    GLuint depthTexture = 0;
    GLenum depthTarget = 0;
    const auto& depth = fbo.depthStencilAttachment;
    if (depth.texture) {
        depthTexture = textureName(depth.texture, TextureUsage::DepthStencilAttachment);
        depthTarget = attachmentTarget(depth.texture->desc(), depth.subresource);
        if (!depthTexture || !depthTarget || !addExtent(*frame, depth.texture->desc(), depth.subresource)) {
            Logger::Error("Invalid OpenGL framebuffer depth attachment.");
            return false;
        }
    }

    const std::string operation = "framebuffer preparation";
    reportPendingOpenGLErrors(operation);
    glGenFramebuffers(1, &frame->name);
    if (!frame->name) {
        checkOpenGLErrors(operation);
        Logger::Error("OpenGL framebuffer allocation returned zero.");
        return false;
    }

    GLint previousDraw = 0, previousRead = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previousDraw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previousRead);
    glBindFramebuffer(GL_FRAMEBUFFER, frame->name);
    for (std::size_t i = 0; i < colorCount; ++i) {
        attachImage(drawBuffers[i], colorTargets[i], colorTextures[i],
            fbo.colorAttachments[i].subresource.mipLevel);
    }
    if (depthTexture) {
        const auto attachment = depth.useStencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
        attachImage(attachment, depthTarget, depthTexture, depth.subresource.mipLevel);
    }
    if (colorCount) {
        glDrawBuffers(static_cast<GLsizei>(colorCount), drawBuffers.data());
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    }
    else {
        glDrawBuffer(GL_NONE);
        glReadBuffer(GL_NONE);
    }

    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, previousDraw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, previousRead);
    const bool succeeded = checkOpenGLErrors(operation);
    if (!succeeded || status != GL_FRAMEBUFFER_COMPLETE) {
        Logger::Error("Framebuffer preparation failed. status=" + std::to_string(status));
        return false;
    }

    Logger::Info("Framebuffer created. id=" + std::to_string(frame->name));
    fbo.resource = std::move(frame);
    return true;
}

bool OpenGLRenderContext::resolveColors(const FrameBufferInfo& source, const FrameBufferInfo& destination) {
    return resolveFramebuffer(source, destination, false);
}

bool OpenGLRenderContext::supportsDepthResolve(TextureFormat format) const {
    return format == TextureFormat::D24_UNorm_S8_UInt;
}

bool OpenGLRenderContext::resolveColorsAndDepth(const FrameBufferInfo& source, const FrameBufferInfo& destination) {
    return resolveFramebuffer(source, destination, true);
}

static bool matchesResolveDepth(const FrameBufferInfo& fbo, TextureUsage usage) {
    const auto& depth = fbo.depthStencilAttachment;
    if (!depth.texture || depth.subresource.mipLevel || depth.subresource.layer) return false;
    const auto& desc = depth.texture->desc();
    const auto& color = fbo.colorAttachments.front().texture->desc();
    return validTextureSamples(desc, false) && hasUsage(desc.usage, usage) &&
        desc.format == TextureFormat::D24_UNorm_S8_UInt && desc.samples == color.samples &&
        desc.width == color.width && desc.height == color.height;
}

bool OpenGLRenderContext::resolveFramebuffer(const FrameBufferInfo& source, const FrameBufferInfo& destination, bool includeDepth) {
    const auto* src = dynamic_cast<const OpenGLFramebuffer*>(source.resource.get());
    const auto* dst = dynamic_cast<const OpenGLFramebuffer*>(destination.resource.get());
    if (!src || !dst || &src->context != this || &dst->context != this ||
        !compatibleColorResolve(source, destination)) return false;

    if (includeDepth && (source.depthStencilAttachment.useStencil != destination.depthStencilAttachment.useStencil ||
        !matchesResolveDepth(source, TextureUsage::ResolveSource) ||
        !matchesResolveDepth(destination, TextureUsage::ResolveDestination))) return false;

    const std::string operation = includeDepth ? "scene color and depth resolve" : "scene color resolve";
    reportPendingOpenGLErrors(operation);
    GLint previousDraw = 0, previousRead = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previousDraw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previousRead);
    const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
    const bool srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, src->name);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst->name);
    const auto count = destination.colorAttachments.size();
    for (std::size_t i = 0; i < count; ++i) {
        glReadBuffer(src->drawBuffers[i]);
        glDrawBuffer(dst->drawBuffers[i]);
        glBlitFramebuffer(0, 0, src->width, src->height, 0, 0, dst->width, dst->height,
            GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    // 深度与模板不受颜色读写槽的选择影响，整帧只解析一次。
    if (includeDepth) {
        const GLbitfield mask = GL_DEPTH_BUFFER_BIT | (source.depthStencilAttachment.useStencil ? GL_STENCIL_BUFFER_BIT : 0);
        glBlitFramebuffer(0, 0, src->width, src->height, 0, 0, dst->width, dst->height, mask, GL_NEAREST);
    }
    glReadBuffer(src->drawBuffers.front());
    glDrawBuffers(static_cast<GLsizei>(count), dst->drawBuffers.data());
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, previousDraw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, previousRead);
    setEnabled(GL_SCISSOR_TEST, scissor);
    setEnabled(GL_FRAMEBUFFER_SRGB, srgb);
    return checkOpenGLErrors(operation);
}

bool OpenGLRenderContext::beginRendering(FrameBufferInfo& fbo) {
    if (passStates_.empty()) reportPendingOpenGLErrors("render pass");
    if (!prepareFramebuffer(fbo)) return false;
    const auto& framebuffer = static_cast<const OpenGLFramebuffer&>(*fbo.resource);
    RenderArea area;
    if (!resolveRenderArea(fbo.area, framebuffer.width, framebuffer.height, area)) {
        Logger::Error("OpenGL pass render area exceeds the attachment extent.");
        return false;
    }
    PassState pass;
    pass.maskedColorWrites = maskedColorWrites_;
    restoreColorWrites();
    pass.area = area;
    if (GLAD_GL_VERSION_4_3 && glInvalidateSubFramebuffer) {
        for (const auto& color : fbo.colorAttachments) {
            if (color.storeAction == AttachmentStoreAction::Discard)
                pass.discardAttachments.push_back(GL_COLOR_ATTACHMENT0 + color.attachment);
        }
        const auto& depth = fbo.depthStencilAttachment;
        if (depth.texture && depth.storeAction == AttachmentStoreAction::Discard) {
            pass.discardAttachments.push_back(GL_DEPTH_ATTACHMENT);
            if (depth.useStencil) pass.discardAttachments.push_back(GL_STENCIL_ATTACHMENT);
        }
    }
    passStates_.push_back(std::move(pass));
    auto& state = passStates_.back();
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &state.drawFramebuffer);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &state.readFramebuffer);
    glGetIntegerv(GL_VIEWPORT, state.viewport);
    glGetIntegerv(GL_SCISSOR_BOX, state.scissor);
    state.scissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
    state.multisample = glIsEnabled(GL_MULTISAMPLE);
    state.depthTest = glIsEnabled(GL_DEPTH_TEST);
    state.cull = glIsEnabled(GL_CULL_FACE);
    state.depthBias = glIsEnabled(GL_POLYGON_OFFSET_FILL);
    GLboolean depthWrite = GL_FALSE;
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depthWrite);
    state.depthWrite = depthWrite;
    glGetIntegerv(GL_CULL_FACE_MODE, &state.cullMode);
    glGetIntegerv(GL_FRONT_FACE, &state.frontFace);
    glGetFloatv(GL_POLYGON_OFFSET_FACTOR, &state.depthBiasSlope);
    glGetFloatv(GL_POLYGON_OFFSET_UNITS, &state.depthBiasConstant);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer.name);
    state.multisampledTarget = framebuffer.samples > 1;
    if (state.multisampledTarget) {
        state.sampleMask = glIsEnabled(GL_SAMPLE_MASK);
        state.sampleCoverage = glIsEnabled(GL_SAMPLE_COVERAGE);
        state.alphaToCoverage = glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE);
        state.alphaToOne = glIsEnabled(GL_SAMPLE_ALPHA_TO_ONE);
        state.sampleShading = glIsEnabled(GL_SAMPLE_SHADING);
        glEnable(GL_MULTISAMPLE);
        glDisable(GL_SAMPLE_MASK);
        glDisable(GL_SAMPLE_COVERAGE);
        glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        glDisable(GL_SAMPLE_ALPHA_TO_ONE);
        glDisable(GL_SAMPLE_SHADING);
    }
    glViewport(area.x, area.y, area.width, area.height);
    glEnable(GL_SCISSOR_TEST);
    glScissor(area.x, area.y, area.width, area.height);

    for (auto& colorAttachment : fbo.colorAttachments) {
        if (colorAttachment.action == AttachmentAction::Clear) {
            glClearBufferfv(GL_COLOR, colorAttachment.attachment, &colorAttachment.clearColor.x);
        }
    }

    if (fbo.depthStencilAttachment.texture && fbo.depthStencilAttachment.action == AttachmentAction::Clear) {
        glDepthMask(GL_TRUE);
        glClearDepth(fbo.depthStencilAttachment.depthClearValue);
        glClearStencil(fbo.depthStencilAttachment.stencilClearValue);
        glClear(GL_DEPTH_BUFFER_BIT | (fbo.depthStencilAttachment.useStencil ? GL_STENCIL_BUFFER_BIT : 0));
        glDepthMask(GL_FALSE);
    }
    return true;
}

void OpenGLRenderContext::endRendering() {
    if (passStates_.empty()) return;
    const auto& state = passStates_.back();
    restoreColorWrites();
    for (auto slot : state.maskedColorWrites)
        glColorMaski(slot, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    maskedColorWrites_ = state.maskedColorWrites;
    restoreFragmentStorageBindings(state.fragmentStorage);
    if (!state.textures.empty()) {
        GLint activeUnit = GL_TEXTURE0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &activeUnit);
        for (const auto& binding : state.textures) {
            glActiveTexture(GL_TEXTURE0 + binding.slot);
            glBindTexture(binding.target, binding.previousName);
        }
        glActiveTexture(activeUnit);
    }
    if (!state.discardAttachments.empty()) {
        glInvalidateSubFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLsizei>(state.discardAttachments.size()),
            state.discardAttachments.data(), state.area.x, state.area.y, state.area.width, state.area.height);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, state.drawFramebuffer);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, state.readFramebuffer);
    glViewport(state.viewport[0], state.viewport[1], state.viewport[2], state.viewport[3]);
    glScissor(state.scissor[0], state.scissor[1], state.scissor[2], state.scissor[3]);
    setEnabled(GL_SCISSOR_TEST, state.scissorEnabled);
    setEnabled(GL_MULTISAMPLE, state.multisample);
    if (state.multisampledTarget) {
        setEnabled(GL_SAMPLE_MASK, state.sampleMask);
        setEnabled(GL_SAMPLE_COVERAGE, state.sampleCoverage);
        setEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE, state.alphaToCoverage);
        setEnabled(GL_SAMPLE_ALPHA_TO_ONE, state.alphaToOne);
        setEnabled(GL_SAMPLE_SHADING, state.sampleShading);
    }
    setEnabled(GL_DEPTH_TEST, state.depthTest);
    glDepthMask(state.depthWrite);
    setEnabled(GL_CULL_FACE, state.cull);
    glCullFace(state.cullMode);
    glFrontFace(state.frontFace);
    setEnabled(GL_POLYGON_OFFSET_FILL, state.depthBias);
    glPolygonOffset(state.depthBiasSlope, state.depthBiasConstant);
    passStates_.pop_back();
}

GLenum getBlendFactor(BlendFactor & factor) {

    switch (factor) {
    case BlendFactor::Zero:
        return GL_ZERO;
    case BlendFactor::One:
        return GL_ONE;
    case BlendFactor::SrcColor:
        return GL_SRC_COLOR;
    case BlendFactor::OneMinusSrcColor:
        return GL_ONE_MINUS_SRC_COLOR;
    case BlendFactor::DstColor:
        return GL_DST_COLOR;
    case BlendFactor::OneMinusDstColor:
        return GL_ONE_MINUS_DST_COLOR;
    case BlendFactor::SrcAlpha:
        return GL_SRC_ALPHA;
    case BlendFactor::OneMinusSrcAlpha:
        return GL_ONE_MINUS_SRC_ALPHA;
    case BlendFactor::DstAlpha:
        return GL_DST_ALPHA;
    case BlendFactor::OneMinusDstAlpha:
        return GL_ONE_MINUS_DST_ALPHA;
    case BlendFactor::ConstantColor:
        return GL_CONSTANT_COLOR;
    case BlendFactor::OneMinusConstantColor:
        return GL_ONE_MINUS_CONSTANT_COLOR;
    case BlendFactor::ConstantAlpha:
        return GL_CONSTANT_ALPHA;
    case BlendFactor::OneMinusConstantAlpha:
        return GL_ONE_MINUS_CONSTANT_ALPHA;
    case BlendFactor::SrcAlphaSaturate:
        return GL_SRC_ALPHA_SATURATE;
    case BlendFactor::Src1Color:
#ifdef GL_SRC1_COLOR
        return GL_SRC1_COLOR;
#else
        return GL_CONSTANT_COLOR;
#endif
    case BlendFactor::OneMinusSrc1Color:
#ifdef GL_ONE_MINUS_SRC1_COLOR
        return GL_ONE_MINUS_SRC1_COLOR;
#else
        return GL_ONE_MINUS_SRC_COLOR;
#endif
    case BlendFactor::Src1Alpha:
#ifdef GL_SRC1_ALPHA
        return GL_SRC1_ALPHA;
#else
        return GL_SRC_ALPHA;
#endif
    case BlendFactor::OneMinusSrc1Alpha:
#ifdef GL_ONE_MINUS_SRC1_ALPHA
        return GL_ONE_MINUS_SRC1_ALPHA;
#else
        return GL_ONE_MINUS_SRC_ALPHA;
#endif
    }

    return GL_ONE;
}

void OpenGLRenderContext::restoreColorWrites() {
    for (auto slot : maskedColorWrites_) glColorMaski(slot, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    maskedColorWrites_.clear();
}

void OpenGLRenderContext::bindPipeline(GraphicsPipeline& pipeline) {

    if (!pipeline.shader) {
        Logger::Error("bindPipeline called with null shader.");
        return;
    }

    pipeline.shader->use();
    const auto slope = pipeline.rasterizationState.depthBiasSlope;
    const auto constant = pipeline.rasterizationState.depthBiasConstant;
    setEnabled(GL_POLYGON_OFFSET_FILL, slope != 0.0f || constant != 0.0f);
    glPolygonOffset(slope, constant);

    // 即使关闭面剔除，gl_FrontFacing 仍由顶点绕序决定。
    glFrontFace(pipeline.rasterizationState.frontFaceDir == FrontFaceDir::CCW ? GL_CCW : GL_CW);
    if (pipeline.rasterizationState.cullMode != CullMode::None) {
        glEnable(GL_CULL_FACE);
        glCullFace(pipeline.rasterizationState.cullMode == CullMode::Back ? GL_BACK : GL_FRONT);
    } else {
        glDisable(GL_CULL_FACE);
    }

    glDisable(GL_BLEND);
    auto blendOp = [](BlendOp op) -> GLenum {
        switch (op) {
        case BlendOp::Subtract: return GL_FUNC_SUBTRACT;
        case BlendOp::ReverseSubtract: return GL_FUNC_REVERSE_SUBTRACT;
        case BlendOp::Min: return GL_MIN;
        case BlendOp::Max: return GL_MAX;
        default: return GL_FUNC_ADD;
        }
    };
    restoreColorWrites();
    for (auto& attachment : pipeline.rasterizationState.blendState.attachmentsBlendState) {
        if (!attachment.writeColor) {
            glColorMaski(attachment.attachment, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            maskedColorWrites_.push_back(attachment.attachment);
        }
        auto& state = attachment.blendState;
        if (!state.enabled) { glDisablei(GL_BLEND, attachment.attachment); continue; }
        glEnablei(GL_BLEND, attachment.attachment);
        glBlendFuncSeparatei(attachment.attachment, getBlendFactor(state.srcColor),
            getBlendFactor(state.destColor), getBlendFactor(state.srcAlpha), getBlendFactor(state.destAlpha));
        glBlendEquationSeparatei(attachment.attachment, blendOp(state.colorOp), blendOp(state.alphaOp));
    }

}

namespace {
struct OpenGLIndexBuffer {
    StorageCharge storage;
    GLuint name = 0;
    ~OpenGLIndexBuffer() { if (name) glDeleteBuffers(1, &name); }
};

class OpenGLGeometry final : public Geometry {
public:
    OpenGLGeometry(const OpenGLRenderContext& owner, GeometryDesc description)
        : context(owner), desc(std::move(description)) {}
    ~OpenGLGeometry() override {
        if (stream) glDeleteBuffers(1, &stream);
        if (vao) glDeleteVertexArrays(1, &vao);
        if (vertices) glDeleteBuffers(1, &vertices);
    }

    const OpenGLRenderContext& context;
    GeometryDesc desc;
    GLuint vao = 0;
    // 流与几何共享生命周期。每次改写时由驱动保留仍被在途绘制使用的旧存储。
    mutable GLuint stream = 0;
    mutable StorageCharge streamStorage;
    StorageCharge vertexStorage;
    GLuint vertices = 0;
    // 顶点补丁不改变拓扑。各版本持有同一份只读索引，独立拥有 VAO 和顶点缓冲。
    std::shared_ptr<OpenGLIndexBuffer> indices;
};

bool supportedVertexLayout(const VertexLayout& layout) {
    if (!validVertexLayout(layout)) return false;
    GLint attributes = 0;
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &attributes);
    if (attributes <= 0) return false;
    for (const auto& attribute : layout.attributes) {
        if (attribute.location >= static_cast<std::uint32_t>(attributes)) return false;
    }
    // OpenGL 4.2 和 4.3 没有可查询的顶点步长上限。
    if (GLAD_GL_VERSION_4_4) {
        GLint stride = 0;
        glGetIntegerv(GL_MAX_VERTEX_ATTRIB_STRIDE, &stride);
        if (stride <= 0 || layout.strideBytes > static_cast<std::size_t>(stride)) return false;
    }
    return true;
}

void bindVertexAttribute(const VertexAttribute& attribute, GLsizei stride) {
    const auto* offset = reinterpret_cast<const void*>(attribute.offsetBytes);
    glEnableVertexAttribArray(attribute.location);
    switch (attribute.format) {
    case VertexFormat::Float32:
        glVertexAttribPointer(attribute.location, attribute.components, GL_FLOAT, GL_FALSE, stride, offset);
        break;
    case VertexFormat::UInt16:
        // 关节索引保持无符号整数，避免经过浮点属性转换。
        glVertexAttribIPointer(attribute.location, attribute.components, GL_UNSIGNED_SHORT, stride, offset);
        break;
    case VertexFormat::UNorm8:
        glVertexAttribPointer(attribute.location, attribute.components, GL_UNSIGNED_BYTE, GL_TRUE, stride, offset);
        break;
    }
}

class ScopedBufferBinding {
public:
    ScopedBufferBinding(GLenum target, GLenum binding, GLuint buffer) : target_(target) {
        glGetIntegerv(binding, &previous_);
        glBindBuffer(target_, buffer);
    }
    ~ScopedBufferBinding() { glBindBuffer(target_, static_cast<GLuint>(previous_)); }
private:
    GLenum target_;
    GLint previous_ = 0;
};

GLuint uploadBuffer(GLenum target, GLenum binding, const void* data, GLsizeiptr sizeInByte) {
    const std::string operation = "mesh buffer upload";
    reportPendingOpenGLErrors(operation);
    GLuint buffer = 0;
    glGenBuffers(1, &buffer);
    bool bound = false;
    if (buffer) {
        const ScopedBufferBinding bind(target, binding, buffer);
        bound = checkOpenGLErrors(operation);
        if (bound) glBufferData(target, sizeInByte, data, GL_STATIC_DRAW);
    }
    const bool success = checkOpenGLErrors(operation) && bound;
    if (!success && buffer) glDeleteBuffers(1, &buffer);
    return success ? buffer : 0;
}

bool prepareVertexArray(OpenGLGeometry& geometry) {
    GLint previousVAO = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previousVAO);
    glGenVertexArrays(1, &geometry.vao);
    bool bound = false;
    if (geometry.vao) {
        glBindVertexArray(geometry.vao);
        const ScopedBufferBinding vertices(GL_ARRAY_BUFFER, GL_ARRAY_BUFFER_BINDING, geometry.vertices);
        // 绑定失败时不能修改调用方原来的 VAO。
        bound = checkOpenGLErrors("vertex array binding");
        if (bound) {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, geometry.indices ? geometry.indices->name : 0);
            const auto& layout = geometry.desc.layout;
            for (const auto& attribute : layout.attributes) {
                bindVertexAttribute(attribute, static_cast<GLsizei>(layout.strideBytes));
            }
        }
        glBindVertexArray(static_cast<GLuint>(previousVAO));
    }
    return checkOpenGLErrors("vertex layout preparation") && bound;
}

bool patchVertices(const OpenGLGeometry& source, OpenGLGeometry& destination, const std::vector<VertexPatch>& patches) {
    const auto stride = static_cast<GLsizeiptr>(source.desc.layout.strideBytes);
    {
        const ScopedBufferBinding read(GL_COPY_READ_BUFFER, GL_COPY_READ_BUFFER_BINDING, source.vertices);
        const ScopedBufferBinding write(GL_COPY_WRITE_BUFFER, GL_COPY_WRITE_BUFFER_BINDING, destination.vertices);
        if (!checkOpenGLErrors("vertex patch binding")) return false;

        // 补丁按顶点排序且互不相邻。设备内只复制未修改的间隙，旧版本始终只读。
        GLintptr cursor = 0;
        const auto copyUntil = [&](GLintptr end) {
            if (end > cursor) glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, cursor, cursor, end - cursor);
        };
        for (const auto& patch : patches) {
            const GLintptr start = patch.firstVertex * stride;
            const GLsizeiptr bytes = patch.vertexCount * stride;
            copyUntil(start);
            glBufferSubData(GL_COPY_WRITE_BUFFER, start, bytes, patch.data);
            cursor = start + bytes;
        }
        copyUntil(source.desc.vertexCount * stride);
    }
    return checkOpenGLErrors("vertex patch upload");
}

GLenum glTopology(PrimitiveTopology topology) {
    return topology == PrimitiveTopology::Lines ? GL_LINES : GL_TRIANGLES;
}
} // 匿名命名空间结束

std::unique_ptr<Geometry> OpenGLRenderContext::createGeometry(const GeometryDesc& desc,
    const void* vertices, const void* indices) {
    const auto stride = desc.layout.strideBytes;
    const auto drawLimit = static_cast<std::uint32_t>((std::numeric_limits<GLsizei>::max)());
    const auto bufferLimit = static_cast<std::size_t>((std::numeric_limits<GLsizeiptr>::max)());
    if (!vertices || !desc.vertexCount || !supportedVertexLayout(desc.layout) ||
        desc.vertexCount > drawLimit || desc.indexCount > drawLimit || stride > drawLimit ||
        desc.vertexCount > bufferLimit / stride ||
        (desc.indexCount && (!indices || desc.indexCount > bufferLimit / indexSize(desc.indexType)))) {
        Logger::Error("OpenGL geometry creation rejected invalid vertex or index data.");
        return nullptr;
    }
    auto geometry = std::make_unique<OpenGLGeometry>(*this, desc);
    geometry->vertices = uploadBuffer(GL_ARRAY_BUFFER, GL_ARRAY_BUFFER_BINDING, vertices,
        static_cast<GLsizeiptr>(desc.vertexCount * stride));
    if (!geometry->vertices) return nullptr;
    geometry->vertexStorage.assign(memory_, StorageClass::Vertex, desc.vertexCount * stride);
    if (desc.indexCount) {
        geometry->indices = std::make_shared<OpenGLIndexBuffer>();
        geometry->indices->name = uploadBuffer(GL_COPY_WRITE_BUFFER, GL_COPY_WRITE_BUFFER_BINDING, indices,
            static_cast<GLsizeiptr>(desc.indexCount * indexSize(desc.indexType)));
        if (!geometry->indices->name) return nullptr;
        geometry->indices->storage.assign(memory_, StorageClass::Index, desc.indexCount * indexSize(desc.indexType));
    }
    if (!prepareVertexArray(*geometry)) return nullptr;
    return geometry;
}

std::unique_ptr<Geometry> OpenGLRenderContext::cloneGeometry(const Geometry& source, const VertexLayout& layout,
    const std::vector<VertexPatch>& patches) {
    const auto* original = dynamic_cast<const OpenGLGeometry*>(&source);
    if (!original || &original->context != this || !validVertexPatches(original->desc, layout, patches) ||
        !supportedVertexLayout(layout)) {
        Logger::Error("OpenGL geometry clone rejected invalid source, layout or vertex patches.");
        return nullptr;
    }
    const auto& desc = original->desc;
    auto next = std::make_unique<OpenGLGeometry>(*this,
        GeometryDesc{layout, desc.vertexCount, desc.indexCount, desc.indexType});
    next->indices = original->indices;
    next->vertices = uploadBuffer(GL_COPY_WRITE_BUFFER, GL_COPY_WRITE_BUFFER_BINDING, nullptr,
        static_cast<GLsizeiptr>(desc.vertexCount * layout.strideBytes));
    if (!next->vertices) return nullptr;
    next->vertexStorage.assign(memory_, StorageClass::Vertex, desc.vertexCount * layout.strideBytes);
    if (!patchVertices(*original, *next, patches) || !prepareVertexArray(*next)) return nullptr;
    return next;
}

void OpenGLRenderContext::draw(const Geometry& resource, std::uint32_t first, std::uint32_t count,
    PrimitiveTopology topology) {
    const auto* geometry = dynamic_cast<const OpenGLGeometry*>(&resource);
    if (!geometry || &geometry->context != this || first > geometry->desc.vertexCount ||
        count > geometry->desc.vertexCount - first) {
        Logger::Error("OpenGL draw rejected an invalid geometry range or context.");
        return;
    }
    if (!bindDrawParameters(geometry->desc.layout)) {
        // 直接绘制的调用方在结束阶段后检查错误。
        drawParameterUploadFailed_ = true;
        return;
    }
    glBindVertexArray(geometry->vao);
    glDrawArrays(glTopology(topology), first, count);
    recordDraw(topology, false, count);
    glBindVertexArray(0);
    restoreDrawParameters();
}

void OpenGLRenderContext::beginMeshDraws() {
    if (meshDrawDepth_++ != 0) return;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previousVertexArray_);
    // 入口可能刚从宿主返回，不能凭上一次引擎绘制推断当前程序。
    meshProgramBound_ = false;
}

void OpenGLRenderContext::endMeshDraws() noexcept {
    if (--meshDrawDepth_ != 0) return;
    glBindVertexArray(static_cast<GLuint>(previousVertexArray_));
    restoreDrawParameters();
}

void OpenGLRenderContext::drawIndexed(const Geometry& resource, std::uint32_t first, std::uint32_t count,
    PrimitiveTopology topology) {
    OpenGLRenderContext::drawIndexedInstanced(resource, first, count, 1, topology);
}

bool OpenGLRenderContext::drawIndexedInstanced(const Geometry& resource, std::uint32_t first, std::uint32_t count,
    std::uint32_t instances, PrimitiveTopology topology) {
    if (!instances || instances > 0x7fffffffU || count > 0x7fffffffU) return false;
    const auto* geometry = dynamic_cast<const OpenGLGeometry*>(&resource);
    if (!geometry || &geometry->context != this || !geometry->indices || first > geometry->desc.indexCount ||
        count > geometry->desc.indexCount - first) {
        Logger::Error("OpenGL indexed draw rejected an invalid geometry range or context.");
        return false;
    }
    if (!bindDrawParameters(geometry->desc.layout)) {
        drawParameterUploadFailed_ = true;
        return false;
    }
    glBindVertexArray(geometry->vao);
    recordDraw(topology, true, count, false, instances);
    const auto type = geometry->desc.indexType == IndexType::UInt16 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;
    const auto* offset = reinterpret_cast<const void*>(first * indexSize(geometry->desc.indexType));
    if (instances == 1) glDrawElements(glTopology(topology), count, type, offset);
    else glDrawElementsInstanced(glTopology(topology), count, type, offset, instances);
    if (!meshDrawDepth_) glBindVertexArray(0);
    restoreDrawParameters();
    return true;
}

bool OpenGLRenderContext::drawInstanceStream(const Geometry& resource, const VertexLayout& layout,
    const void* records, std::size_t bytes, std::uint32_t count) {
    const auto* geometry = dynamic_cast<const OpenGLGeometry*>(&resource);
    if (!geometry || &geometry->context != this || !geometry->indices || passStates_.empty() ||
        !records || !count || count > 0x7fffffffU || !supportedVertexLayout(layout) ||
        layout.strideBytes > bytes / count || bytes > static_cast<std::size_t>((std::numeric_limits<GLsizeiptr>::max)()))
        return false;

    auto inputs = geometry->desc.layout;
    for (const auto& column : layout.attributes) {
        for (const auto& existing : inputs.attributes)
            if (existing.location == column.location) return false;
        inputs.attributes.push_back(column);
    }
    // 两路各有自己的步长。反射只需要合起来的位置与类型。
    if (!geometry->stream) glGenBuffers(1, &geometry->stream);
    if (!geometry->stream) return false;
    const ScopedBufferBinding binding(GL_ARRAY_BUFFER, GL_ARRAY_BUFFER_BINDING, geometry->stream);
    const auto length = layout.strideBytes * count;
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(length), records, GL_STREAM_DRAW);
    if (!checkOpenGLErrors("instance stream upload")) return false;
    geometry->streamStorage.assign(memory_, StorageClass::Vertex, length);
    if (!bindDrawParameters(inputs)) {
        drawParameterUploadFailed_ = true;
        return false;
    }
    GLint previous = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previous);
    glBindVertexArray(geometry->vao);
    for (const auto& column : layout.attributes) {
        bindVertexAttribute(column, static_cast<GLsizei>(layout.strideBytes));
        glVertexAttribDivisor(column.location, 1);
    }
    const auto type = geometry->desc.indexType == IndexType::UInt16 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;
    glDrawElementsInstanced(GL_TRIANGLES, geometry->desc.indexCount, type, nullptr, count);
    recordDraw(PrimitiveTopology::Triangles, true, geometry->desc.indexCount, false, count);
    for (const auto& column : layout.attributes) {
        glVertexAttribDivisor(column.location, 0);
        glDisableVertexAttribArray(column.location);
    }
    glBindVertexArray(static_cast<GLuint>(previous));
    restoreDrawParameters();
    return true;
}

bool OpenGLRenderContext::drawIndirect(const Geometry& resource, const Buffer& commands, std::size_t offset,
    PrimitiveTopology topology) {
    const auto* geometry = dynamic_cast<const OpenGLGeometry*>(&resource);
    const auto name = bufferName(commands);
    if (!geometry || &geometry->context != this || !name || !glDrawArraysIndirect || passStates_.empty() ||
        !validIndirectDrawBuffer(commands, offset)) return false;
    try {
        if (!bindDrawParameters(geometry->desc.layout)) return false;
    } catch (const std::invalid_argument& error) {
        Logger::Error(std::string("OpenGL indirect draw failed. reason=") + error.what());
        return false;
    }
    GLint previousArray = 0, previousCommands = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previousArray);
    glGetIntegerv(GL_DRAW_INDIRECT_BUFFER_BINDING, &previousCommands);
    glBindVertexArray(geometry->vao);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, name);
    recordDraw(topology, false, 0, true);
    glDrawArraysIndirect(glTopology(topology), reinterpret_cast<const void*>(offset));
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, static_cast<GLuint>(previousCommands));
    glBindVertexArray(static_cast<GLuint>(previousArray));
    restoreDrawParameters();
    return checkOpenGLErrors("OpenGL indirect draw");
}

void OpenGLRenderContext::setDepthStencilState(const DepthStencilState& depthStencilState) {

    depthStencilState.depthTest ?glEnable(GL_DEPTH_TEST) : glDisable(GL_DEPTH_TEST);
    depthStencilState.depthWrite ? glDepthMask(GL_TRUE) : glDepthMask(GL_FALSE);

}

//void OpenGLRenderContext::setClearAction(unsigned int action) {
//    glClear(action);
//}
//
//void OpenGLRenderContext::setClearColor(float r, float g, float b, float a) {
//    glClearColor(r, g, b, a);
//}

// 统一缓冲区对象（UBO）的操作
NAMESPACE_END
