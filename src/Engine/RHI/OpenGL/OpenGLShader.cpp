#include "OpenGLRenderContext.h"

#include <RHI/Shader.h>
#include <Base/Logger.h>
#include <glad.h>
#include <sstream>

NAMESPACE_START

namespace {
std::string shaderSourcePreview(const char* source) {
    std::istringstream input(source);
    std::ostringstream preview;
    std::string line;
    constexpr int maxLines = 80;
    for (int lineNumber = 1; lineNumber <= maxLines && std::getline(input, line); ++lineNumber) {
        preview << lineNumber << ": " << line << "\n";
    }
    if (std::getline(input, line)) preview << "... source truncated after " << maxLines << " lines\n";
    return preview.str();
}

class OpenGLShader final : public Shader {
public:
    explicit OpenGLShader(const std::string& debugName) : debugName_(debugName) {}
    ~OpenGLShader() override {
        if (program_) glDeleteProgram(program_);
    }

    bool compileAndReplace(const char* vertex, const char* fragment, const char* geometry) override;
    bool isValid() const override { return program_ != 0; }
    void use() const override { glUseProgram(program_); }

    void setInt(const char* name, int value) const override {
        glUniform1i(glGetUniformLocation(program_, name), value);
    }
    void setFloat(const char* name, float value) const override {
        glUniform1f(glGetUniformLocation(program_, name), value);
    }
    void setVec2(const char* name, const glm::vec2& value) const override {
        glUniform2fv(glGetUniformLocation(program_, name), 1, &value[0]);
    }
    void setVec3(const char* name, const glm::vec3& value) const override {
        glUniform3fv(glGetUniformLocation(program_, name), 1, &value[0]);
    }
    void setMat4(const char* name, const glm::mat4& value) const override {
        glUniformMatrix4fv(glGetUniformLocation(program_, name), 1, GL_FALSE, &value[0][0]);
    }

private:
    GLuint compileStage(GLenum type, const char* stage, const char* source) const;

    std::string debugName_;
    GLuint program_ = 0;
};

GLuint OpenGLShader::compileStage(GLenum type, const char* stage, const char* source) const {
    const GLuint shader = glCreateShader(type);
    if (!shader) {
        Logger::Error("Shader allocation failed. name=" + debugName_ + ", stage=" + stage);
        return 0;
    }
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);

    GLint compiled = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled) return shader;

    GLchar log[4096] = {};
    glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
    glDeleteShader(shader);
    Logger::Error("Shader compile failed. name=" + debugName_ + ", stage=" + stage +
        "\n" + log + "\nSource preview:\n" + shaderSourcePreview(source));
    return 0;
}

bool OpenGLShader::compileAndReplace(const char* vertex, const char* fragment, const char* geometry) {
    if (!vertex || !fragment) {
        Logger::Error("Shader source is null. name=" + debugName_);
        return false;
    }

    const GLuint candidate = glCreateProgram();
    if (!candidate) {
        Logger::Error("Shader program allocation failed. name=" + debugName_);
        return false;
    }

    const struct { GLenum type; const char* name; const char* source; } stages[] = {
        {GL_VERTEX_SHADER, "VERTEX", vertex},
        {GL_FRAGMENT_SHADER, "FRAGMENT", fragment},
        {GL_GEOMETRY_SHADER, "GEOMETRY", geometry}
    };
    for (const auto& stage : stages) {
        if (!stage.source) continue;
        const GLuint shader = compileStage(stage.type, stage.name, stage.source);
        if (!shader) {
            glDeleteProgram(candidate);
            return false;
        }
        glAttachShader(candidate, shader);
        glDeleteShader(shader);
    }

    glLinkProgram(candidate);
    GLint linked = GL_FALSE;
    glGetProgramiv(candidate, GL_LINK_STATUS, &linked);
    if (!linked) {
        GLchar log[4096] = {};
        glGetProgramInfoLog(candidate, sizeof(log), nullptr, log);
        glDeleteProgram(candidate);
        Logger::Error("Shader link failed. name=" + debugName_ + "\n" + log);
        return false;
    }

    if (program_) glDeleteProgram(program_);
    program_ = candidate;
    return true;
}
}

std::unique_ptr<Shader> OpenGLRenderContext::createShader(const std::string& debugName) {
    return std::unique_ptr<Shader>(new OpenGLShader(debugName));
}

NAMESPACE_END
