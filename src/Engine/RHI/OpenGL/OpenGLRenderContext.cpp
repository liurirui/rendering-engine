#include "OpenGLRenderContext.h"
#include "OpenGLErrors.h"
#include <array>
#include <glad.h>
#include<Base/Logger.h>
#include <RHI/Shader.h>
#include<iostream>
#include<string>


NAMESPACE_START

FrameBufferInfo::~FrameBufferInfo() {
    if (id_) glDeleteFramebuffers(1, &id_);
}

bool OpenGLRenderContext::prepareFramebuffer(FrameBufferInfo& fbo) {
    if (fbo.id_) return true;

    std::array<GLuint, 8> colorTextures{};
    std::array<GLenum, 8> drawBuffers{};
    const auto colorCount = fbo.colorAttachments.size();
    if (colorCount > drawBuffers.size() || (colorCount == 0 && !fbo.depthStencilAttachment.texture)) {
        Logger::Error("Invalid OpenGL framebuffer attachment count.");
        return false;
    }

    for (std::size_t i = 0; i < colorCount; ++i) {
        const auto& attachment = fbo.colorAttachments[i];
        colorTextures[i] = textureName(attachment.texture, TextureUsage::ColorAttachment);
        if (attachment.attachment != i || !colorTextures[i]) {
            Logger::Error("Invalid OpenGL framebuffer color attachment. index=" + std::to_string(i));
            return false;
        }
        drawBuffers[i] = GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(i);
    }

    GLuint depthTexture = 0;
    if (fbo.depthStencilAttachment.texture) {
        depthTexture = textureName(fbo.depthStencilAttachment.texture, TextureUsage::DepthStencilAttachment);
        if (!depthTexture) return false;
    }

    const std::string operation = "framebuffer preparation";
    reportPendingOpenGLErrors(operation);
    GLuint candidate = 0;
    glGenFramebuffers(1, &candidate);
    if (!candidate) {
        checkOpenGLErrors(operation);
        Logger::Error("OpenGL framebuffer allocation returned zero.");
        return false;
    }

    GLint previousDraw = 0, previousRead = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previousDraw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previousRead);
    glBindFramebuffer(GL_FRAMEBUFFER, candidate);
    for (std::size_t i = 0; i < colorCount; ++i) {
        glFramebufferTexture2D(GL_FRAMEBUFFER, drawBuffers[i], GL_TEXTURE_2D, colorTextures[i], 0);
    }
    if (depthTexture) {
        const auto attachment = fbo.depthStencilAttachment.useStencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
        glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, GL_TEXTURE_2D, depthTexture, 0);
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
        glDeleteFramebuffers(1, &candidate);
        Logger::Error("Framebuffer preparation failed. status=" + std::to_string(status));
        return false;
    }

    fbo.id_ = candidate;
    Logger::Info("Framebuffer created. id=" + std::to_string(candidate));
    return true;
}

bool OpenGLRenderContext::beginRendering(FrameBufferInfo& fbo) {
    if (!prepareFramebuffer(fbo)) return false;
    glBindFramebuffer(GL_FRAMEBUFFER, fbo.id_);

    for (auto& colorAttachment : fbo.colorAttachments) {
        if (colorAttachment.action == AttachmentAction::Clear) {
            glClearBufferfv(GL_COLOR, colorAttachment.attachment, &colorAttachment.clearColor.x);
        }
    }

    if (fbo.depthStencilAttachment.texture && fbo.depthStencilAttachment.action == AttachmentAction::Clear) {
        glDepthMask(GL_TRUE);
        glClearDepth(fbo.depthStencilAttachment.depthClearValue);
        glClearStencil(fbo.depthStencilAttachment.stencilClearValue);
        glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        glDepthMask(GL_FALSE);
    }
    return true;
}

void OpenGLRenderContext::endRendering() {

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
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

void OpenGLRenderContext::bindPipeline(GraphicsPipeline& pipeline) {

    if (!pipeline.shader) {
        Logger::Error("bindPipeline called with null shader.");
        return;
    }

    pipeline.shader->use();

    // gl_FrontFacing still depends on the winding when face culling is disabled.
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
    for (auto& attachment : pipeline.rasterizationState.blendState.attachmentsBlendState) {
        auto& state = attachment.blendState;
        if (!state.enabled) { glDisablei(GL_BLEND, attachment.attachment); continue; }
        glEnablei(GL_BLEND, attachment.attachment);
        glBlendFuncSeparatei(attachment.attachment, getBlendFactor(state.srcColor),
            getBlendFactor(state.destColor), getBlendFactor(state.srcAlpha), getBlendFactor(state.destAlpha));
        glBlendEquationSeparatei(attachment.attachment, blendOp(state.colorOp), blendOp(state.alphaOp));
    }

}

void OpenGLRenderContext::bindIndexBuffer(unsigned int bufferID) {
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, bufferID);
}

namespace {
GLuint uploadBuffer(GLenum target, GLenum binding, const void* data, int sizeInByte) {
    const std::string operation = "mesh buffer upload";
    reportPendingOpenGLErrors(operation);
    GLint previous = 0;
    glGetIntegerv(binding, &previous);
    GLuint buffer = 0;
    glGenBuffers(1, &buffer);
    if (buffer) {
        glBindBuffer(target, buffer);
        glBufferData(target, sizeInByte, data, GL_STATIC_DRAW);
        glBindBuffer(target, previous);
    }
    const bool success = checkOpenGLErrors(operation);
    if (!success && buffer) glDeleteBuffers(1, &buffer);
    return success ? buffer : 0;
}
}

unsigned int OpenGLRenderContext::createIndexBuffer(const void* data, int sizeInByte) {
    return uploadBuffer(GL_COPY_WRITE_BUFFER, GL_COPY_WRITE_BUFFER_BINDING, data, sizeInByte);
}

unsigned int OpenGLRenderContext::createVertexBuffer(const void* data, int sizeInByte) {
    return uploadBuffer(GL_ARRAY_BUFFER, GL_ARRAY_BUFFER_BINDING, data, sizeInByte);
}

unsigned int OpenGLRenderContext::createVertexArray(unsigned int vertexBufferID) {
    return createVertexArray(vertexBufferID, 0);
}

unsigned int OpenGLRenderContext::createVertexArray(unsigned int vertexBufferID, unsigned int indexBufferID) {
    if (!vertexBufferID) return 0;
    const std::string operation = "vertex array preparation";
    reportPendingOpenGLErrors(operation);
    GLint previous = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previous);
    GLuint vertexArray = 0;
    glGenVertexArrays(1, &vertexArray);
    if (vertexArray) {
        glBindVertexArray(vertexArray);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBufferID);
        glBindVertexArray(previous);
    }
    const bool success = checkOpenGLErrors(operation);
    if (!success && vertexArray) glDeleteVertexArrays(1, &vertexArray);
    return success ? vertexArray : 0;
}

void OpenGLRenderContext::setUpVertexBufferLayoutInfo(unsigned int vertexBufferID, unsigned int vertexBufferLayoutID, int size, int stride, int location, int offset) {

    glBindBuffer(GL_ARRAY_BUFFER, vertexBufferID);
    if (vertexBufferLayoutID > 0) {
        glBindVertexArray(vertexBufferLayoutID);
    }

    // position attribute
    glEnableVertexAttribArray(location);
    glVertexAttribPointer(location, size, GL_FLOAT, GL_FALSE, stride, (void*)(offset * sizeof(float)));
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void OpenGLRenderContext::drawLines(int first, int numVertex) {
    glDrawArrays(GL_LINES, first, numVertex);
}

void OpenGLRenderContext::drawArrays(int first, int numVertex) {

    glDrawArrays(GL_TRIANGLES, first, numVertex);
}

void OpenGLRenderContext::drawElements(unsigned int count, const void* indices) {

    glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_INT, indices);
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

void OpenGLRenderContext::bindVertexBuffer(unsigned int bufferID) {
    glBindBuffer(GL_ARRAY_BUFFER, bufferID);
}

void OpenGLRenderContext::bindVertexArray(unsigned int vaoID) {
    glBindVertexArray(vaoID);
}

void OpenGLRenderContext::deleteVertexBuffer(unsigned int bufferID) {
    glDeleteBuffers(1, &bufferID);
}

void OpenGLRenderContext::deleteIndexBuffer(unsigned int bufferID) {
    glDeleteBuffers(1, &bufferID);
}

void OpenGLRenderContext::deleteVertexArray(unsigned int vaoID) {
    glDeleteVertexArrays(1, &vaoID);
}

// Uniform Buffer Object (UBO) methods implementation
NAMESPACE_END
