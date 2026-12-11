#include "OpenGLRenderContext.h"

#include <RHI/Shader.h>
#include <RHI/ShaderLayout.h>
#include <Base/Logger.h>
#include <glad.h>
#include <algorithm>
#include <limits>
#include <sstream>
#include <stdexcept>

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

void releaseProgram(GLuint program, GLuint replacement = 0) {
    if (!program) return;
    GLint current = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &current);
    // 先切换仍在使用的程序，避免后续命令保存一个将于解绑时删除的句柄。
    if (static_cast<GLuint>(current) == program) glUseProgram(replacement);
    glDeleteProgram(program);
}

ShaderValueLayout glValueLayout(GLenum type) {
    const auto count = [type](GLenum first) { return static_cast<std::uint32_t>(type - first + 2); };
    if (type >= GL_FLOAT_VEC2 && type <= GL_FLOAT_VEC4) return {ShaderScalarType::Float, count(GL_FLOAT_VEC2), 1};
    if (type >= GL_INT_VEC2 && type <= GL_INT_VEC4) return {ShaderScalarType::Int, count(GL_INT_VEC2), 1};
    if (type >= GL_UNSIGNED_INT_VEC2 && type <= GL_UNSIGNED_INT_VEC4) return {ShaderScalarType::UInt, count(GL_UNSIGNED_INT_VEC2), 1};
    if (type >= GL_BOOL_VEC2 && type <= GL_BOOL_VEC4) return {ShaderScalarType::Bool, count(GL_BOOL_VEC2), 1};
    if (type >= GL_DOUBLE_VEC2 && type <= GL_DOUBLE_VEC4) return {ShaderScalarType::Double, count(GL_DOUBLE_VEC2), 1};
    switch (type) {
        case GL_FLOAT: return {ShaderScalarType::Float, 1, 1};
        case GL_INT: return {ShaderScalarType::Int, 1, 1};
        case GL_UNSIGNED_INT: return {ShaderScalarType::UInt, 1, 1};
        case GL_BOOL: return {ShaderScalarType::Bool, 1, 1};
        case GL_DOUBLE: return {ShaderScalarType::Double, 1, 1};
        case GL_FLOAT_MAT2: return {ShaderScalarType::Float, 2, 2};
        case GL_FLOAT_MAT3: return {ShaderScalarType::Float, 3, 3};
        case GL_FLOAT_MAT4: return {ShaderScalarType::Float, 4, 4};
        case GL_FLOAT_MAT2x3: return {ShaderScalarType::Float, 3, 2};
        case GL_FLOAT_MAT2x4: return {ShaderScalarType::Float, 4, 2};
        case GL_FLOAT_MAT3x2: return {ShaderScalarType::Float, 2, 3};
        case GL_FLOAT_MAT3x4: return {ShaderScalarType::Float, 4, 3};
        case GL_FLOAT_MAT4x2: return {ShaderScalarType::Float, 2, 4};
        case GL_FLOAT_MAT4x3: return {ShaderScalarType::Float, 3, 4};
        case GL_DOUBLE_MAT2: return {ShaderScalarType::Double, 2, 2};
        case GL_DOUBLE_MAT3: return {ShaderScalarType::Double, 3, 3};
        case GL_DOUBLE_MAT4: return {ShaderScalarType::Double, 4, 4};
        case GL_DOUBLE_MAT2x3: return {ShaderScalarType::Double, 3, 2};
        case GL_DOUBLE_MAT2x4: return {ShaderScalarType::Double, 4, 2};
        case GL_DOUBLE_MAT3x2: return {ShaderScalarType::Double, 2, 3};
        case GL_DOUBLE_MAT3x4: return {ShaderScalarType::Double, 4, 3};
        case GL_DOUBLE_MAT4x2: return {ShaderScalarType::Double, 2, 4};
        case GL_DOUBLE_MAT4x3: return {ShaderScalarType::Double, 3, 4};
        default: return {};
    }
}

GLint programValue(GLuint program, GLenum field) {
    GLint value = 0;
    glGetProgramiv(program, field, &value);
    return value;
}

ShaderBlockLayout glBlockLayout(GLuint program, GLuint index) {
    const auto value = [program, index](GLenum field) {
        GLint result = 0;
        glGetActiveUniformBlockiv(program, index, field, &result);
        return result;
    };
    ShaderBlockLayout block;
    block.name.resize(static_cast<std::size_t>(value(GL_UNIFORM_BLOCK_NAME_LENGTH)));
    GLsizei length = 0;
    glGetActiveUniformBlockName(program, index, static_cast<GLsizei>(block.name.size()), &length, block.name.data());
    block.name.resize(static_cast<std::size_t>(length));
    block.scope = shaderParameterScope(block.name);
    block.binding = static_cast<std::uint32_t>(value(GL_UNIFORM_BLOCK_BINDING));
    block.byteSize = static_cast<std::size_t>(value(GL_UNIFORM_BLOCK_DATA_SIZE));
    if (value(GL_UNIFORM_BLOCK_REFERENCED_BY_VERTEX_SHADER)) block.stages |= shaderStageMask(GraphicsShaderStage::Vertex);
    if (value(GL_UNIFORM_BLOCK_REFERENCED_BY_FRAGMENT_SHADER)) block.stages |= shaderStageMask(GraphicsShaderStage::Fragment);
    if (value(GL_UNIFORM_BLOCK_REFERENCED_BY_GEOMETRY_SHADER)) block.stages |= shaderStageMask(GraphicsShaderStage::Geometry);
    return block;
}

ShaderSamplerLayout glSamplerLayout(GLuint program, std::string name, GLenum type, GLint elements) {
    ShaderSamplerLayout sampler{std::move(name), type == GL_SAMPLER_CUBE ? TextureKind::Cube : TextureKind::TwoD, 0, {}};
    const auto firstIndex = sampler.name.rfind("[0]");
    for (GLint element = 0; element < elements; ++element) {
        auto elementName = sampler.name;
        if (elements > 1) {
            const auto suffix = "[" + std::to_string(element) + "]";
            if (firstIndex == std::string::npos) elementName += suffix;
            else elementName.replace(firstIndex, 3, suffix);
        }
        const auto uniform = glGetUniformLocation(program, elementName.c_str());
        GLint unit = -1;
        if (uniform >= 0) glGetUniformiv(program, uniform, &unit);
        sampler.bindings.push_back(unit);
    }
    return sampler;
}

void reflectGlUniforms(GLuint program, ShaderProgramLayout& layout) {
    const auto count = static_cast<GLuint>(programValue(program, GL_ACTIVE_UNIFORMS));
    std::string nameBuffer(static_cast<std::size_t>(programValue(program, GL_ACTIVE_UNIFORM_MAX_LENGTH)), '\0');
    for (GLuint index = 0; index < count; ++index) {
        GLsizei length = 0;
        GLint elements = 0;
        GLenum nativeType = 0;
        glGetActiveUniform(program, index, static_cast<GLsizei>(nameBuffer.size()), &length, &elements, &nativeType, nameBuffer.data());
        auto name = nameBuffer.substr(0, static_cast<std::size_t>(length));
        const auto location = [program, index](GLenum field) {
            GLint result = 0;
            glGetActiveUniformsiv(program, 1, &index, field, &result);
            return result;
        };
        const auto blockIndex = location(GL_UNIFORM_BLOCK_INDEX);
        if (blockIndex >= 0) {
            auto& block = layout.blocks[static_cast<std::size_t>(blockIndex)];
            const std::string prefix = block.name + ".";
            if (name.compare(0, prefix.size(), prefix) == 0) name.erase(0, prefix.size());
            block.members.push_back({std::move(name), glValueLayout(nativeType),
                static_cast<std::size_t>(location(GL_UNIFORM_OFFSET)), static_cast<std::uint32_t>(elements),
                static_cast<std::size_t>(location(GL_UNIFORM_ARRAY_STRIDE)), static_cast<std::size_t>(location(GL_UNIFORM_MATRIX_STRIDE)),
                location(GL_UNIFORM_IS_ROW_MAJOR) != 0});
        } else if (nativeType == GL_SAMPLER_2D || nativeType == GL_SAMPLER_CUBE) {
            layout.samplers.push_back(glSamplerLayout(program, std::move(name), nativeType, elements));
        }
    }
}

ShaderProgramLayout reflectGlProgram(GLuint program, bool geometry) {
    ShaderProgramLayout layout;
    layout.stages = shaderStageMask(GraphicsShaderStage::Vertex) | shaderStageMask(GraphicsShaderStage::Fragment);
    if (geometry) layout.stages |= shaderStageMask(GraphicsShaderStage::Geometry);
    const auto blockCount = static_cast<GLuint>(programValue(program, GL_ACTIVE_UNIFORM_BLOCKS));
    for (GLuint index = 0; index < blockCount; ++index) layout.blocks.push_back(glBlockLayout(program, index));
    reflectGlUniforms(program, layout);
    const auto attribCount = static_cast<GLuint>(programValue(program, GL_ACTIVE_ATTRIBUTES));
    std::string nameBuffer(static_cast<std::size_t>(programValue(program, GL_ACTIVE_ATTRIBUTE_MAX_LENGTH)), '\0');
    for (GLuint index = 0; index < attribCount; ++index) {
        GLsizei length = 0;
        GLint elements = 0;
        GLenum type = 0;
        glGetActiveAttrib(program, index, static_cast<GLsizei>(nameBuffer.size()), &length, &elements, &type, nameBuffer.data());
        const auto location = glGetAttribLocation(program, nameBuffer.c_str());
        if (location < 0) continue;
        ShaderVertexInputLayout input;
        input.name = nameBuffer.substr(0, static_cast<std::size_t>(length));
        input.location = static_cast<std::uint32_t>(location);
        input.type = glValueLayout(type);
        const auto count = static_cast<std::uint32_t>(elements);
        if (count > 1) input.arrayDimensions.push_back(count);
        input.locationCount = input.type.columns * count;
        layout.vertexInputs.push_back(std::move(input));
    }
    finalizeShaderProgramLayout(layout);
    return layout;
}

class OpenGLShader final : public Shader {
public:
    explicit OpenGLShader(const std::string& debugName) : debugName_(debugName) {}
    ~OpenGLShader() override { releaseProgram(program_); }

    bool compileAndReplace(const char* vertex, const char* fragment, const char* geometry) override;
    bool isValid() const override { return program_ != 0; }
    const ShaderProgramLayout* programLayout() const override { return isValid() ? &layout_ : nullptr; }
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
    std::string debugName_;
    GLuint program_ = 0;
    ShaderProgramLayout layout_;
};

GLuint compileStage(const std::string& debugName, GLenum type, const char* stage, const char* source) {
    const GLuint shader = glCreateShader(type);
    if (!shader) {
        Logger::Error("Shader allocation failed. name=" + debugName + ", stage=" + stage);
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
    Logger::Error("Shader compile failed. name=" + debugName + ", stage=" + stage +
        "\n" + log + "\nSource preview:\n" + shaderSourcePreview(source));
    return 0;
}

struct ShaderStageSource {
    GLenum type;
    const char* name;
    const char* source;
};

template<std::size_t Size>
GLuint compileProgram(const std::string& debugName, const ShaderStageSource (&stages)[Size]) {
    const GLuint candidate = glCreateProgram();
    if (!candidate) {
        Logger::Error("Shader program allocation failed. name=" + debugName);
        return 0;
    }

    for (const auto& stage : stages) {
        if (!stage.source) continue;
        const GLuint shader = compileStage(debugName, stage.type, stage.name, stage.source);
        if (!shader) {
            glDeleteProgram(candidate);
            return 0;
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
        Logger::Error("Shader link failed. name=" + debugName + "\n" + log);
        return 0;
    }
    return candidate;
}

bool OpenGLShader::compileAndReplace(const char* vertex, const char* fragment, const char* geometry) {
    if (!vertex || !fragment) {
        Logger::Error("Shader source is null. name=" + debugName_);
        return false;
    }
    const ShaderStageSource stages[] = {
        {GL_VERTEX_SHADER, "VERTEX", vertex},
        {GL_FRAGMENT_SHADER, "FRAGMENT", fragment},
        {GL_GEOMETRY_SHADER, "GEOMETRY", geometry}
    };
    const auto candidate = compileProgram(debugName_, stages);
    if (!candidate) return false;
    ShaderProgramLayout layout;
    try {
        layout = reflectGlProgram(candidate, geometry != nullptr);
    } catch (const std::exception& error) {
        glDeleteProgram(candidate);
        Logger::Error("OpenGL shader reflection failed. name=" + debugName_ + ", reason=" + error.what());
        return false;
    }
    releaseProgram(program_, candidate);
    program_ = candidate;
    layout_ = std::move(layout);
    return true;
}

class OpenGLBuffer final : public Buffer {
public:
    OpenGLBuffer(const OpenGLRenderContext& owner, const BufferDesc& desc) : Buffer(desc), owner(owner) {}
    ~OpenGLBuffer() override { if (name) glDeleteBuffers(1, &name); }

    const OpenGLRenderContext& owner;
    GLuint name = 0;
};

class OpenGLComputePipeline final : public ComputePipeline {
public:
    OpenGLComputePipeline(const OpenGLRenderContext& owner, const ComputeCapabilities& capabilities, ComputePipelineLayout layout, GLuint name)
        : ComputePipeline(std::move(layout)), owner(owner), capabilities(capabilities), name(name) {}
    ~OpenGLComputePipeline() override { releaseProgram(name); }

    const OpenGLRenderContext& owner;
    ComputeCapabilities capabilities;
    GLuint name;
};

GLint activeResources(GLuint program, GLenum interfaceType) {
    GLint count = 0;
    glGetProgramInterfaceiv(program, interfaceType, GL_ACTIVE_RESOURCES, &count);
    return count;
}

std::optional<ComputePipelineLayout> reflectComputeLayout(GLuint program, const ComputePipelineDesc& desc,
    const ComputeCapabilities& capabilities) {
    const GLint blockCount = activeResources(program, GL_SHADER_STORAGE_BLOCK);
    const GLint imageCount = activeResources(program, GL_UNIFORM);
    if (blockCount < 0 || static_cast<std::size_t>(blockCount) != desc.storageBuffers.size() ||
        imageCount < 0 || static_cast<std::size_t>(imageCount) != desc.storageImages.size() ||
        activeResources(program, GL_UNIFORM_BLOCK) || activeResources(program, GL_ATOMIC_COUNTER_BUFFER)) return std::nullopt;

    GLint size[3]{};
    glGetProgramiv(program, GL_COMPUTE_WORK_GROUP_SIZE, size);
    ComputePipelineLayout layout;
    for (std::size_t axis = 0; axis < layout.localSize.size(); ++axis) {
        if (size[axis] <= 0) return std::nullopt;
        layout.localSize[axis] = static_cast<std::uint32_t>(size[axis]);
    }
    if (!validComputeLocalSize(capabilities.workGroups, layout.localSize)) return std::nullopt;

    for (GLint index = 0; index < blockCount; ++index) {
        constexpr GLenum properties[] = {GL_BUFFER_BINDING, GL_BUFFER_DATA_SIZE};
        GLint values[2]{};
        glGetProgramResourceiv(program, GL_SHADER_STORAGE_BLOCK, index, 2, properties, 2, nullptr, values);
        const auto slot = std::find_if(desc.storageBuffers.begin(), desc.storageBuffers.end(), [&values](const auto& candidate) {
            return values[0] >= 0 && candidate.binding == static_cast<std::uint32_t>(values[0]);
        });
        if (slot == desc.storageBuffers.end() || values[1] < 0 ||
            static_cast<std::uint64_t>(values[1]) > capabilities.maxStorageBufferRange) return std::nullopt;
        if (std::any_of(layout.storageBuffers.begin(), layout.storageBuffers.end(), [&slot](const auto& binding) {
            return binding.slot.binding == slot->binding;
        })) return std::nullopt;
        layout.storageBuffers.push_back({*slot, static_cast<std::size_t>(values[1])});
    }
    for (GLint index = 0; index < imageCount; ++index) {
        constexpr GLenum properties[] = {GL_TYPE, GL_LOCATION, GL_ARRAY_SIZE};
        GLint values[3]{};
        glGetProgramResourceiv(program, GL_UNIFORM, index, 3, properties, 3, nullptr, values);
        if (values[0] != GL_IMAGE_2D || values[1] < 0 || values[2] != 1) return std::nullopt;
        GLint binding = -1;
        glGetUniformiv(program, values[1], &binding);
        const auto matches = [binding](const auto& item) {
            return binding >= 0 && item.binding == static_cast<std::uint32_t>(binding);
        };
        const auto slot = std::find_if(desc.storageImages.begin(), desc.storageImages.end(), matches);
        if (slot == desc.storageImages.end() || std::any_of(layout.storageImages.begin(), layout.storageImages.end(), matches)) return std::nullopt;
        layout.storageImages.push_back(*slot);
    }
    return layout;
}

GLenum imageAccess(TextureAccess access) {
    if (access == TextureAccess::StorageRead) return GL_READ_ONLY;
    if (access == TextureAccess::StorageWrite) return GL_WRITE_ONLY;
    return GL_READ_WRITE;
}

struct OpenGLImageUnit {
    GLint name = 0;
    GLint level = 0;
    GLint layered = 0;
    GLint layer = 0;
    GLint access = GL_READ_ONLY;
    GLint format = GL_R8;

    void capture(GLuint unit) {
        glGetIntegeri_v(GL_IMAGE_BINDING_NAME, unit, &name);
        glGetIntegeri_v(GL_IMAGE_BINDING_LEVEL, unit, &level);
        glGetIntegeri_v(GL_IMAGE_BINDING_LAYERED, unit, &layered);
        glGetIntegeri_v(GL_IMAGE_BINDING_LAYER, unit, &layer);
        glGetIntegeri_v(GL_IMAGE_BINDING_ACCESS, unit, &access);
        glGetIntegeri_v(GL_IMAGE_BINDING_FORMAT, unit, &format);
    }

    void restore(GLuint unit) const {
        glBindImageTexture(unit, static_cast<GLuint>(name), level, layered == GL_TRUE, layer,
            static_cast<GLenum>(access), static_cast<GLenum>(format));
    }
};
}

std::unique_ptr<Shader> OpenGLRenderContext::createShader(const std::string& debugName) {
    return std::unique_ptr<Shader>(new OpenGLShader(debugName));
}

std::unique_ptr<Buffer> OpenGLRenderContext::createBuffer(const BufferDesc& desc, const void* initialData) {
    if (!desc.byteSize || desc.byteSize > static_cast<std::size_t>((std::numeric_limits<GLsizeiptr>::max)()) ||
        !validBufferUsage(desc.usage) || !passStates_.empty() ||
        (hasUsage(desc.usage, BufferUsage::Storage) && !computeCapabilities()) ||
        (hasUsage(desc.usage, BufferUsage::Indirect) && !glDrawArraysIndirect) ||
        (desc.hostAccess == BufferHostAccess::Readback && !glGetBufferSubData)) return {};
    auto buffer = std::make_unique<OpenGLBuffer>(*this, desc);
    glGenBuffers(1, &buffer->name);
    if (!buffer->name) return {};
    GLint previousBuffer = 0;
    glGetIntegerv(GL_COPY_WRITE_BUFFER_BINDING, &previousBuffer);
    glBindBuffer(GL_COPY_WRITE_BUFFER, buffer->name);
    glBufferData(GL_COPY_WRITE_BUFFER, static_cast<GLsizeiptr>(desc.byteSize), initialData,
        desc.hostAccess == BufferHostAccess::Readback ? GL_DYNAMIC_READ : GL_DYNAMIC_COPY);
    glBindBuffer(GL_COPY_WRITE_BUFFER, static_cast<GLuint>(previousBuffer));
    if (!checkErrors("OpenGL buffer creation")) return {};
    return buffer;
}

unsigned int OpenGLRenderContext::bufferName(const Buffer& buffer) const {
    const auto* native = dynamic_cast<const OpenGLBuffer*>(&buffer);
    return native && &native->owner == this ? native->name : 0;
}

std::unique_ptr<ComputePipeline> OpenGLRenderContext::createComputePipeline(const ComputePipelineDesc& desc) {
    const auto capabilities = computeCapabilities();
    if (!capabilities || desc.source.empty() || !validComputeSlots(*capabilities, desc) ||
        std::any_of(desc.storageImages.begin(), desc.storageImages.end(), [&](const auto& image) {
            return !supportsStorageImageFormat(image.format);
        })) return {};
    const ShaderStageSource stages[] = {{GL_COMPUTE_SHADER, "COMPUTE", desc.source.c_str()}};
    const auto program = compileProgram(desc.debugName, stages);
    if (!program) return {};
    struct CandidateProgram {
        GLuint name;
        ~CandidateProgram() { if (name) glDeleteProgram(name); }
    } candidate{program};
    auto layout = reflectComputeLayout(program, desc, *capabilities);
    const bool noErrors = checkErrors("OpenGL compute reflection");
    if (!layout || !noErrors) {
        Logger::Error("OpenGL compute resources do not match the pipeline layout. name=" + desc.debugName);
        return {};
    }
    auto pipeline = std::make_unique<OpenGLComputePipeline>(*this, *capabilities, std::move(*layout), program);
    candidate.name = 0;
    return pipeline;
}

bool OpenGLRenderContext::transitionBuffer(const Buffer& buffer, BufferRange range, BufferAccess previous, BufferAccess next) {
    if (!bufferName(buffer) || !passStates_.empty() || !validBufferTransition(buffer, range, previous, next)) return false;
    if (!hasUsage(buffer.desc().usage, BufferUsage::Storage) || previous == BufferAccess::Undefined ||
        (previous == next && !writesStorage(previous))) return true;
    // GL 屏障按后续访问类型选择，实际同步范围由驱动管理。
    GLbitfield bits = GL_SHADER_STORAGE_BARRIER_BIT;
    if (next == BufferAccess::IndirectRead) bits = GL_COMMAND_BARRIER_BIT;
    else if (next == BufferAccess::HostRead) bits = GL_BUFFER_UPDATE_BARRIER_BIT;
    glMemoryBarrier(bits);
    return checkErrors("OpenGL buffer barrier");
}

bool OpenGLRenderContext::dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
    const std::array<std::uint32_t, 3>& groupCount) {
    return dispatch(pipeline, buffers, groupCount, {});
}

bool OpenGLRenderContext::dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
    const std::array<std::uint32_t, 3>& groupCount, const std::vector<ComputeImageBinding>& images) {
    const auto* compute = dynamic_cast<const OpenGLComputePipeline*>(&pipeline);
    if (!compute || &compute->owner != this || !glDispatchCompute || !passStates_.empty() ||
        (!images.empty() && !glBindImageTexture) ||
        !validComputeDispatch(compute->capabilities, pipeline.layout(), buffers, groupCount, images)) return false;
    struct StorageBindingState {
        GLuint name;
        GLint previousName = 0;
        GLint64 previousOffset = 0;
        GLint64 previousSize = 0;
    };
    std::vector<StorageBindingState> states;
    states.reserve(buffers.size());
    for (const auto& binding : buffers) {
        const auto name = bufferName(*binding.buffer);
        if (!name) return false;
        states.push_back({name});
    }
    struct StorageImageState {
        GLuint name;
        GLenum format;
        GLenum access;
        OpenGLImageUnit previous;
    };
    std::vector<StorageImageState> imageStates;
    imageStates.reserve(images.size());
    for (const auto& image : images) {
        const auto name = textureName(image.texture, TextureUsage::Storage);
        if (!name) return false;
        const auto& slots = pipeline.layout().storageImages;
        const auto slot = std::find_if(slots.begin(), slots.end(), [&](const auto& candidate) { return candidate.binding == image.binding; });
        imageStates.push_back({name, imageNativeFormat(slot->format), imageAccess(slot->access), {}});
    }

    GLint previousProgram = 0, previousBuffer = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &previousProgram);
    glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING, &previousBuffer);
    if (previousProgram) {
        GLint deletePending = GL_FALSE;
        glGetProgramiv(static_cast<GLuint>(previousProgram), GL_DELETE_STATUS, &deletePending);
        // 宿主可能已请求删除外部程序。解绑会使它失效，此时无法恢复原绑定。
        if (deletePending == GL_TRUE) return false;
    }
    for (std::size_t i = 0; i < buffers.size(); ++i) {
        const auto slot = buffers[i].binding;
        auto& state = states[i];
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, slot, &state.previousName);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_START, slot, &state.previousOffset);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_SIZE, slot, &state.previousSize);
    }
    for (std::size_t i = 0; i < images.size(); ++i) imageStates[i].previous.capture(images[i].binding);
    if (!checkErrors("OpenGL compute binding snapshot")) return false;

    glUseProgram(compute->name);
    for (std::size_t i = 0; i < buffers.size(); ++i) {
        const auto& binding = buffers[i];
        glBindBufferRange(GL_SHADER_STORAGE_BUFFER, binding.binding, states[i].name,
            static_cast<GLintptr>(binding.range.offset), static_cast<GLsizeiptr>(binding.range.byteSize));
    }
    for (std::size_t i = 0; i < images.size(); ++i) {
        const auto& state = imageStates[i];
        glBindImageTexture(images[i].binding, state.name, static_cast<GLint>(images[i].subresource.mipLevel), GL_FALSE, 0,
            state.access, state.format);
    }
    const bool bound = checkErrors("OpenGL compute bindings");
    if (bound) glDispatchCompute(groupCount[0], groupCount[1], groupCount[2]);

    for (std::size_t i = 0; i < images.size(); ++i) imageStates[i].previous.restore(images[i].binding);
    for (std::size_t i = 0; i < buffers.size(); ++i) {
        const auto slot = buffers[i].binding;
        const auto& state = states[i];
        const auto name = static_cast<GLuint>(state.previousName);
        // 未绑定或 BindBufferBase 的整缓冲区绑定，查询长度均为零。
        if (state.previousSize == 0) {
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, slot, name);
        } else {
            glBindBufferRange(GL_SHADER_STORAGE_BUFFER, slot, name,
                static_cast<GLintptr>(state.previousOffset), static_cast<GLsizeiptr>(state.previousSize));
        }
    }
    // 索引绑定也会修改通用绑定，因此最后单独恢复通用绑定。
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, static_cast<GLuint>(previousBuffer));
    glUseProgram(static_cast<GLuint>(previousProgram));
    return checkErrors("OpenGL compute dispatch") && bound;
}

bool OpenGLRenderContext::readBuffer(const Buffer& buffer, BufferRange range, void* destination) {
    const auto name = bufferName(buffer);
    if (!name || !passStates_.empty() || !destination || !buffer.contains(range) ||
        buffer.desc().hostAccess != BufferHostAccess::Readback) return false;
    GLint previousBuffer = 0;
    glGetIntegerv(GL_COPY_READ_BUFFER_BINDING, &previousBuffer);
    glBindBuffer(GL_COPY_READ_BUFFER, name);
    glGetBufferSubData(GL_COPY_READ_BUFFER, static_cast<GLintptr>(range.offset),
        static_cast<GLsizeiptr>(range.byteSize), destination);
    glBindBuffer(GL_COPY_READ_BUFFER, static_cast<GLuint>(previousBuffer));
    return checkErrors("OpenGL buffer readback");
}

NAMESPACE_END
