#pragma once

#include <glad.h>
#include <glm/vec3.hpp>

inline glm::vec3 openGLColorQuantizationLevels(GLenum attachment) {
#ifdef __EMSCRIPTEN__
    (void)attachment;
    return glm::vec3(255.f);
#else
    GLint componentType = GL_NONE;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, attachment,
        GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE, &componentType);
    if (componentType != GL_UNSIGNED_NORMALIZED) return glm::vec3(0.f);

    const auto levels = [attachment](GLenum channel) {
        GLint bits = 0;
        glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, attachment, channel, &bits);
        return bits > 0 && bits <= 16 ? static_cast<float>((1u << bits) - 1u) : 0.f;
    };
    return {levels(GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE), levels(GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE),
        levels(GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE)};
#endif
}

class ScopedOpenGLShaderDither {
public:
    explicit ScopedOpenGLShaderDither(bool enabled) : restore_(enabled && glIsEnabled(GL_DITHER)) {
        // 着色器已加入量化扰动。避免驱动再次抖动，并恢复之后绘制 HUD 所需的窗口状态。
        if (restore_) glDisable(GL_DITHER);
    }
    ~ScopedOpenGLShaderDither() { if (restore_) glEnable(GL_DITHER); }
    ScopedOpenGLShaderDither(const ScopedOpenGLShaderDither&) = delete;
    ScopedOpenGLShaderDither& operator=(const ScopedOpenGLShaderDither&) = delete;
private:
    bool restore_;
};
