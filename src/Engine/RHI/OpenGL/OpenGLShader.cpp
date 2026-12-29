#include "OpenGLRenderContext.h"
#include "OpenGLErrors.h"

#include <RHI/Shader.h>
#include <RHI/ShaderLayout.h>
#include <Base/Logger.h>
#include <glad.h>
#include <algorithm>
#include <cstring>
#include <deque>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>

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
    block.activeStages = block.stages;
    return block;
}

std::string uniformElementName(const std::string& name, std::uint32_t elements, std::uint32_t element) {
    if (elements <= 1) return name;
    auto elementName = name;
    const auto firstIndex = name.rfind("[0]");
    const auto suffix = "[" + std::to_string(element) + "]";
    if (firstIndex == std::string::npos) elementName += suffix;
    else elementName.replace(firstIndex, 3, suffix);
    return elementName;
}

ShaderSamplerLayout glSamplerLayout(GLuint program, std::string name, GLenum type, GLint elements) {
    const auto kind = type == GL_SAMPLER_CUBE ? TextureKind::Cube : type == GL_SAMPLER_3D ? TextureKind::ThreeD : TextureKind::TwoD;
    ShaderSamplerLayout sampler{std::move(name), kind, 0, {}};
    for (GLint element = 0; element < elements; ++element) {
        const auto elementName = uniformElementName(sampler.name, static_cast<std::uint32_t>(elements),
            static_cast<std::uint32_t>(element));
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
        } else if (nativeType == GL_SAMPLER_2D || nativeType == GL_SAMPLER_3D || nativeType == GL_SAMPLER_CUBE) {
            layout.samplers.push_back(glSamplerLayout(program, std::move(name), nativeType, elements));
        } else if (nativeType == GL_INT_SAMPLER_3D || nativeType == GL_UNSIGNED_INT_SAMPLER_3D) {
            throw std::runtime_error("OpenGL 3D samplers must read floating-point values.");
        } else {
            layout.standaloneUniforms.push_back({std::move(name), glValueLayout(nativeType), static_cast<std::uint32_t>(elements)});
        }
    }
}

void reflectGlFragmentStorage(GLuint program, ShaderProgramLayout& layout, std::uint32_t maximumBlocks) {
    GLint count = 0;
    glGetProgramInterfaceiv(program, GL_SHADER_STORAGE_BLOCK, GL_ACTIVE_RESOURCES, &count);
    if (count < 0 || static_cast<std::uint32_t>(count) > maximumBlocks)
        throw std::runtime_error("OpenGL fragment storage block count exceeds the device limit.");
    for (GLuint index = 0; index < static_cast<GLuint>(count); ++index) {
        constexpr GLenum fields[] = {GL_BUFFER_BINDING, GL_BUFFER_DATA_SIZE, GL_NAME_LENGTH,
            GL_REFERENCED_BY_VERTEX_SHADER, GL_REFERENCED_BY_FRAGMENT_SHADER, GL_REFERENCED_BY_GEOMETRY_SHADER};
        GLint values[6]{};
        glGetProgramResourceiv(program, GL_SHADER_STORAGE_BLOCK, index, 6, fields, 6, nullptr, values);
        if (values[0] < 0 || values[1] <= 0 || values[2] <= 0 || values[3] || !values[4] || values[5])
            throw std::runtime_error("OpenGL graphics storage supports fragment blocks only.");
        ShaderFragmentStorageLayout block;
        block.binding = static_cast<std::uint32_t>(values[0]);
        block.minimumByteSize = static_cast<std::size_t>(values[1]);
        block.name.resize(static_cast<std::size_t>(values[2]));
        GLsizei length = 0;
        glGetProgramResourceName(program, GL_SHADER_STORAGE_BLOCK, index, values[2], &length, block.name.data());
        block.name.resize(static_cast<std::size_t>(length));
        layout.fragmentStorageBuffers.push_back(std::move(block));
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
        if (!supportedVertexInput(input.type))
            throw std::runtime_error("Unsupported OpenGL vertex input type. input=" + input.name);
        const auto count = static_cast<std::uint32_t>(elements);
        if (count > 1) input.arrayDimensions.push_back(count);
        input.locationCount = input.type.columns * count;
        layout.vertexInputs.push_back(std::move(input));
    }
    return layout;
}

struct OpenGLUniformBlock {
    std::uint32_t binding;
    std::vector<unsigned char> bytes;
    std::uint64_t uploadedGeneration = 0;
    std::size_t uploadedOffset = 0;

    void write(std::size_t offset, const void* source, std::size_t count) {
        auto* destination = bytes.data() + offset;
        // 逐字节比较保留浮点位模式。块已变脏时后续写入无需继续比较。
        if (uploadedGeneration && std::memcmp(destination, source, count) == 0) return;
        std::memcpy(destination, source, count);
        uploadedGeneration = 0;
    }
};

struct OpenGLUniformMember {
    std::string name;
    std::size_t block;
    std::size_t offset;
    std::size_t bytes;
    bool rowMajor;
    std::uint32_t contiguousMatrices = 0;
};

struct OpenGLMatrixArray {
    std::string name;
    std::uint32_t count;
    GLint location;
};

// 一个名字可对应独立 uniform、跨块同名成员的连续区间，或被当前变体裁掉的参数。
struct OpenGLParameterAddress {
    GLint location = -1;
    std::size_t first = 0;
    std::size_t count = 0;
};

struct OpenGLParameters {
    std::vector<OpenGLUniformBlock> blocks;
    std::vector<OpenGLUniformMember> members;
    std::vector<OpenGLMatrixArray> matrices;
    // 调用方可传临时数组元素名。deque 追加字符串时已有字符地址不变，查找时无需分配。
    std::deque<std::string> names;
    std::unordered_map<std::string_view, OpenGLParameterAddress> addresses;
};

OpenGLParameters prepareGlParameters(GLuint program, ShaderProgramLayout& layout) {
    OpenGLParameters parameters;
    // 位置仅属于本次链接的程序。与块布局一起发布，热重载失败时继续使用旧表。
    for (const auto& uniform : layout.standaloneUniforms) {
        if (uniform.type.scalar != ShaderScalarType::Float || uniform.type.components != 4 ||
            uniform.type.columns != 4) continue;
        const auto location = glGetUniformLocation(program, uniform.name.c_str());
        if (location >= 0) parameters.matrices.push_back({uniform.name, uniform.arrayCount, location});
    }
    std::set<std::uint32_t> occupied;
    for (const auto& block : layout.blocks)
        if (block.scope == ShaderParameterScope::Legacy) occupied.insert(block.binding);
    for (auto& block : layout.blocks) {
        if (block.scope == ShaderParameterScope::Legacy) continue;
        if (!occupied.insert(block.binding).second) {
            GLint limit = 0;
            glGetIntegerv(GL_MAX_UNIFORM_BUFFER_BINDINGS, &limit);
            std::uint32_t binding = 0;
            while (binding < static_cast<std::uint32_t>(limit) && occupied.count(binding)) ++binding;
            if (limit <= 0 || binding == static_cast<std::uint32_t>(limit)) throw std::runtime_error("OpenGL has no free uniform block binding.");
            const auto index = glGetUniformBlockIndex(program, block.name.c_str());
            glUniformBlockBinding(program, index, binding);
            block.binding = binding;
            occupied.insert(binding);
        }
        const auto blockIndex = parameters.blocks.size();
        parameters.blocks.push_back({block.binding, std::vector<unsigned char>(block.byteSize)});
        block.namedParameters = true;
        for (const auto& member : block.members) {
            const auto& type = member.type;
            if (type.scalar == ShaderScalarType::Unknown || type.scalar == ShaderScalarType::Double) continue;
            if (type.columns != 1 && (type.columns != 4 || type.components != 4 || member.matrixStride != 16)) continue;
            const auto bytes = type.columns * type.components * sizeof(float);
            const bool matrixArray = type.scalar == ShaderScalarType::Float && type.columns == 4 &&
                !member.rowMajor && member.arrayStride == sizeof(glm::mat4);
            for (std::uint32_t element = 0; element < member.arrayCount; ++element) {
                const auto offset = member.offset + element * member.arrayStride;
                if (offset > block.byteSize || bytes > block.byteSize - offset)
                    throw std::runtime_error("OpenGL uniform position exceeds its block.");
                parameters.members.push_back({uniformElementName(member.name, member.arrayCount, element),
                    blockIndex, offset, bytes, member.rowMajor, matrixArray && element == 0 ? member.arrayCount : 0});
            }
        }
    }
    // 参数名在链接后固定。把同名成员连续存放，保留跨块写入及同一块内的原有顺序。
    std::stable_sort(parameters.members.begin(), parameters.members.end(),
        [](const auto& a, const auto& b) { return a.name < b.name; });
    return parameters;
}

} // 匿名命名空间结束

class OpenGLShader final : public Shader {
public:
    OpenGLShader(OpenGLRenderContext& owner, const std::string& debugName) : owner_(owner), debugName_(debugName) {}
    ~OpenGLShader() override {
        if (owner_.activeShader_ == this) owner_.activeShader_ = nullptr;
        releaseProgram(program_);
    }

    bool compileAndReplace(const char* vertex, const char* fragment, const char* geometry) override;
    bool isValid() const override { return program_ != 0; }
    const ShaderProgramLayout* programLayout() const override { return isValid() ? &layout_ : nullptr; }
    void use() const override {
        if (owner_.meshDrawDepth_ && owner_.meshProgramBound_ && owner_.activeShader_ == this) return;
        glUseProgram(program_);
        owner_.activeShader_ = isValid() ? this : nullptr;
        owner_.meshProgramBound_ = true;
    }
    GLuint program() const { return program_; }
    bool bindParameters() const;

    void setInt(const char* name, int value) const override {
        const auto address = parameterAddress(name);
        if (address.location >= 0) glUniform1i(address.location, value);
        else writeParameter(address, &value, sizeof(value));
    }
    void setFloat(const char* name, float value) const override {
        const auto address = parameterAddress(name);
        if (address.location >= 0) glUniform1f(address.location, value);
        else writeParameter(address, &value, sizeof(value));
    }
    void setVec2(const char* name, const glm::vec2& value) const override {
        const auto address = parameterAddress(name);
        if (address.location >= 0) glUniform2fv(address.location, 1, &value[0]);
        else writeParameter(address, &value[0], 2 * sizeof(float));
    }
    void setVec3(const char* name, const glm::vec3& value) const override {
        const auto address = parameterAddress(name);
        if (address.location >= 0) glUniform3fv(address.location, 1, &value[0]);
        else writeParameter(address, &value[0], 3 * sizeof(float));
    }
    void setMat4(const char* name, const glm::mat4& value) const override {
        const auto address = parameterAddress(name);
        if (address.location >= 0) glUniformMatrix4fv(address.location, 1, GL_FALSE, &value[0][0]);
        else writeParameter(address, &value[0][0], 16 * sizeof(float), &value);
    }

    bool setMat4Array(const char* name, const glm::mat4* values, std::uint32_t count) const override {
        if (!name || !values || !count || owner_.activeShader_ != this) return false;
        for (const auto& uniform : parameters_.matrices) {
            if (uniform.count < count || uniform.name != name) continue;
            glUniformMatrix4fv(uniform.location, count, GL_FALSE, &values[0][0][0]);
            return true;
        }
        // 仅接受反射确认的单个连续列主序数组。跨块同名成员或带填充的布局交给逐项路径。
        const auto address = parameterAddress(name);
        if (address.location >= 0 || address.count != 1) return false;
        const auto& first = parameters_.members[address.first];
        if (count > first.contiguousMatrices) return false;
        parameters_.blocks[first.block].write(first.offset, values, count * sizeof(glm::mat4));
        return true;
    }

private:
    OpenGLParameterAddress parameterAddress(const char* name) const {
        if (!name || !program_) return {};
        const std::string_view key(name);
        const auto found = parameters_.addresses.find(key);
        if (found != parameters_.addresses.end()) return found->second;

        OpenGLParameterAddress address;
        address.location = glGetUniformLocation(program_, name);
        if (address.location < 0) {
            const auto& members = parameters_.members;
            auto it = std::lower_bound(members.begin(), members.end(), key,
                [](const auto& member, std::string_view k) { return member.name < k; });
            address.first = static_cast<std::size_t>(it - members.begin());
            for (; it != members.end() && it->name == key; ++it) ++address.count;
        }
        // 外部代码可以不断拼接新名字，超出预算仍按原路径解析。成功重链时随参数布局整体替换。
        if (parameters_.addresses.size() < 1024 && key.size() <= 256) {
            parameters_.names.emplace_back(key);
            parameters_.addresses.emplace(parameters_.names.back(), address);
        }
        return address;
    }

    struct UploadPlan {
        FrameUniformAllocator allocator;
        std::size_t capacity;
        bool refreshStorage;
    };
    bool reserveUniformRanges(UploadPlan& plan) const;

    void writeParameter(OpenGLParameterAddress address, const void* value, std::size_t bytes,
        const glm::mat4* matrix = nullptr) const {
        for (std::size_t i = 0; i < address.count; ++i) {
            const auto& member = parameters_.members[address.first + i];
            if (member.bytes != bytes) continue;
            auto& block = parameters_.blocks[member.block];
            if (member.rowMajor && matrix) {
                const auto transposed = glm::transpose(*matrix);
                block.write(member.offset, &transposed[0][0], bytes);
            } else {
                block.write(member.offset, value, bytes);
            }
        }
    }

    OpenGLRenderContext& owner_;
    std::string debugName_;
    GLuint program_ = 0;
    ShaderProgramLayout layout_;
    mutable OpenGLParameters parameters_;
};

namespace {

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

} // 匿名命名空间结束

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
    OpenGLParameters parameters;
    try {
        layout = reflectGlProgram(candidate, geometry != nullptr);
        if (owner_.computeCapabilities() && glGetProgramResourceName)
            reflectGlFragmentStorage(candidate, layout, owner_.maxFragmentStorageBuffers());
        parameters = prepareGlParameters(candidate, layout);
        finalizeShaderProgramLayout(layout);
    } catch (const std::exception& error) {
        glDeleteProgram(candidate);
        Logger::Error("OpenGL shader reflection failed. name=" + debugName_ + ", reason=" + error.what());
        return false;
    }
    GLint current = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &current);
    const bool wasBound = program_ && static_cast<GLuint>(current) == program_;
    releaseProgram(program_, candidate);
    program_ = candidate;
    layout_ = std::move(layout);
    parameters_ = std::move(parameters);
    if (wasBound) owner_.activeShader_ = this;
    markProgramPublished();
    return true;
}

bool OpenGLShader::reserveUniformRanges(UploadPlan& plan) const {
    for (std::size_t index = 0; index < parameters_.blocks.size(); ++index) {
        const auto& block = parameters_.blocks[index];
        auto& binding = owner_.uniformBindings_[index];
        // 同一存储只追加，不原地覆盖。换视图或扩容后，包括其他着色器在内的旧偏移都失效。
        binding.needsUpload = plan.refreshStorage || !block.uploadedGeneration ||
            block.uploadedGeneration != owner_.uniformStorageGeneration_;
        if (!binding.needsUpload) {
            binding.offset = block.uploadedOffset;
            continue;
        }
        const auto offset = plan.allocator.allocate(block.bytes.size(), owner_.uniformAlignment_, plan.capacity);
        if (!offset) return false;
        binding.offset = *offset;
    }
    return true;
}

bool OpenGLShader::bindParameters() const {
    // 未托管的块直接读取宿主绑定。程序切换到混合布局时，先归还上一程序占用的槽。
    if (parameters_.blocks.size() != layout_.blocks.size()) owner_.restoreUniformSlots();
    if (parameters_.blocks.empty()) return true;
    if (!owner_.uniformAlignment_) {
        GLint alignment = 0;
        glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &alignment);
        if (alignment <= 0) {
            Logger::Error("Could not query OpenGL uniform alignment.");
            return false;
        }
        owner_.uniformAlignment_ = static_cast<std::size_t>(alignment);
    }
    auto& bindings = owner_.uniformBindings_;
    bindings.resize(parameters_.blocks.size());
    UploadPlan plan{owner_.uniformAllocator_, owner_.uniformCapacity_ ? owner_.uniformCapacity_ : 64 * 1024,
        owner_.uniformStorageNeedsRefresh_};
    if (plan.refreshStorage) plan.allocator.reset();
    while (!reserveUniformRanges(plan)) {
        if (plan.capacity > static_cast<std::size_t>((std::numeric_limits<GLsizeiptr>::max)()) / 2) {
            Logger::Error("OpenGL frame uniform storage exhausted.");
            return false;
        }
        plan.capacity *= 2;
        plan.allocator.reset();
        plan.refreshStorage = true;
    }
    if (!owner_.uniformBuffer_) {
        glGenBuffers(1, &owner_.uniformBuffer_);
        if (!owner_.uniformBuffer_) {
            Logger::Error("Could not create OpenGL frame uniform buffer.");
            return false;
        }
    }

    // 在替换 GPU 存储前为新程序的槽留足空间，避免分配失败留下已失效的上传偏移。
    owner_.uniformSlots_.reserve(owner_.uniformSlots_.size() + bindings.size());
    if (owner_.uniformSlots_.empty()) {
        GLint previous = 0;
        glGetIntegerv(GL_UNIFORM_BUFFER_BINDING, &previous);
        owner_.previousUniformBuffer_ = static_cast<GLuint>(previous);
    }
    glBindBuffer(GL_UNIFORM_BUFFER, owner_.uniformBuffer_);
    // 先为整个绘制预留区间，再替换存储。前一次绘制的命令继续引用驱动保留的旧存储。
    if (plan.refreshStorage) glBufferData(GL_UNIFORM_BUFFER, static_cast<GLsizeiptr>(plan.capacity), nullptr, GL_STREAM_DRAW);
    for (std::size_t index = 0; index < parameters_.blocks.size(); ++index) {
        const auto& block = parameters_.blocks[index];
        if (!bindings[index].needsUpload) continue;
        glBufferSubData(GL_UNIFORM_BUFFER, static_cast<GLintptr>(bindings[index].offset),
            static_cast<GLsizeiptr>(block.bytes.size()), block.bytes.data());
    }
    if (!checkOpenGLErrors("upload shader uniform blocks")) {
        glBindBuffer(GL_UNIFORM_BUFFER, owner_.previousUniformBuffer_);
        if (plan.refreshStorage) owner_.uniformStorageNeedsRefresh_ = true;
        return false;
    }
    if (plan.refreshStorage) owner_.uniformStorage_.assign(owner_.memory_, StorageClass::Uniform, plan.capacity);
    for (std::size_t index = 0; index < parameters_.blocks.size(); ++index) {
        const auto& block = parameters_.blocks[index];
        owner_.bindUniformRange(block.binding, bindings[index].offset, block.bytes.size());
    }
    if (!checkOpenGLErrors("bind shader uniform blocks")) {
        owner_.restoreUniformSlots();
        if (plan.refreshStorage) owner_.uniformStorageNeedsRefresh_ = true;
        return false;
    }
    owner_.uniformAllocator_ = plan.allocator;
    owner_.uniformCapacity_ = plan.capacity;
    // 上传和绑定都成功才发布偏移。失败的块保留脏标记，下一次绘制会重试。
    if (plan.refreshStorage) ++owner_.uniformStorageGeneration_;
    for (std::size_t index = 0; index < parameters_.blocks.size(); ++index) {
        if (!bindings[index].needsUpload) continue;
        auto& block = parameters_.blocks[index];
        block.uploadedGeneration = owner_.uniformStorageGeneration_;
        block.uploadedOffset = bindings[index].offset;
    }
    owner_.uniformStorageNeedsRefresh_ = false;
    return true;
}

OpenGLRenderContext::~OpenGLRenderContext() {
    if (uniformBuffer_) glDeleteBuffers(1, &uniformBuffer_);
}

void OpenGLRenderContext::beginViewParameters() {
    uniformStorageNeedsRefresh_ = true;
}

void OpenGLRenderContext::recordDraw(PrimitiveTopology topology, bool indexed, unsigned count, bool indirect, unsigned instances) {
    if (!counter_) return;
    GLint framebuffer = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer);
    // bindDrawParameters 已确认该程序就是当前绑定的程序。
    counter_->record(activeShader_->program(), static_cast<unsigned>(framebuffer), indexed, count,
        topology == PrimitiveTopology::Triangles, indirect, instances);
}

bool OpenGLRenderContext::bindDrawParameters(const VertexLayout& layout) {
    GLint current = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &current);
    if (!activeShader_ || static_cast<GLuint>(current) != activeShader_->program())
        throw std::invalid_argument("OpenGL draw requires a bound graphics program from this context.");
    // 即使程序没有参数块，也要核对反射中数组元素和矩阵各列占用的属性位置。
    const auto& program = *activeShader_->programLayout();
    if (!compatibleVertexInputs(program, layout))
        throw std::invalid_argument("OpenGL vertex layout is incompatible with the active graphics program.");
    const auto& required = program.fragmentStorageBuffers;
    if (!required.empty() && (passStates_.empty() || std::any_of(required.begin(), required.end(), [&](const auto& slot) {
        const auto& bindings = passStates_.back().fragmentStorage;
        return std::none_of(bindings.begin(), bindings.end(), [&](const auto& binding) {
            return binding.slot == slot.binding && binding.byteSize >= slot.minimumByteSize;
        });
    }))) {
        Logger::Error("OpenGL draw missing a required fragment storage buffer range.");
        return false;
    }
    if (activeShader_->bindParameters()) return true;
    uniformBindings_.clear();
    return false;
}

void OpenGLRenderContext::bindUniformRange(unsigned slot, std::size_t offset, std::size_t size) {
    auto it = std::find_if(uniformSlots_.begin(), uniformSlots_.end(),
        [slot](const UniformSlot& entry) { return entry.slot == slot; });
    if (it == uniformSlots_.end()) {
        UniformSlot saved;
        saved.slot = slot;
        GLint name = 0;
        glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, slot, &name);
        if (name) {
            saved.previousName = static_cast<GLuint>(name);
            glGetInteger64i_v(GL_UNIFORM_BUFFER_START, slot, &saved.previousStart);
            glGetInteger64i_v(GL_UNIFORM_BUFFER_SIZE, slot, &saved.previousSize);
        }
        uniformSlots_.push_back(saved);
        it = uniformSlots_.end() - 1;
    }
    // 同一缓冲对象替换存储不会解绑已有的索引区间。内容更新由上传代次单独管理。
    if (it->boundOffset == offset && it->boundSize == size) return;
    glBindBufferRange(GL_UNIFORM_BUFFER, slot, uniformBuffer_,
        static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(size));
    it->boundOffset = offset;
    it->boundSize = size;
}

void OpenGLRenderContext::restoreUniformSlots() {
    if (uniformSlots_.empty()) return;
    // 驱动以零区间长度表示整缓冲绑定或空槽。恢复索引绑定后再还原通用绑定。
    for (const auto& binding : uniformSlots_) {
        if (binding.previousSize > 0) {
            glBindBufferRange(GL_UNIFORM_BUFFER, binding.slot, binding.previousName,
                static_cast<GLintptr>(binding.previousStart), static_cast<GLsizeiptr>(binding.previousSize));
        } else {
            glBindBufferBase(GL_UNIFORM_BUFFER, binding.slot, binding.previousName);
        }
    }
    glBindBuffer(GL_UNIFORM_BUFFER, previousUniformBuffer_);
    uniformSlots_.clear();
}

namespace {

class OpenGLBuffer final : public Buffer {
public:
    OpenGLBuffer(const OpenGLRenderContext& owner, const BufferDesc& desc) : Buffer(desc), owner(owner) {}
    StorageCharge storage;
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
    const GLint uniformCount = activeResources(program, GL_UNIFORM);
    if (blockCount < 0 || static_cast<std::size_t>(blockCount) != desc.storageBuffers.size() ||
        uniformCount < 0 || static_cast<std::size_t>(uniformCount) != desc.storageImages.size() + desc.sampledTextureSlots.size() ||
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
    for (GLint index = 0; index < uniformCount; ++index) {
        constexpr GLenum properties[] = {GL_TYPE, GL_LOCATION, GL_ARRAY_SIZE};
        GLint values[3]{};
        glGetProgramResourceiv(program, GL_UNIFORM, index, 3, properties, 3, nullptr, values);
        if (values[1] < 0 || values[2] != 1) return std::nullopt;
        GLint binding = -1;
        glGetUniformiv(program, values[1], &binding);
        if (binding < 0) return std::nullopt;
        if (values[0] == GL_SAMPLER_2D) {
            const auto slot = static_cast<std::uint32_t>(binding);
            if (std::find(desc.sampledTextureSlots.begin(), desc.sampledTextureSlots.end(), slot) == desc.sampledTextureSlots.end() ||
                std::find(layout.sampledTextureSlots.begin(), layout.sampledTextureSlots.end(), slot) != layout.sampledTextureSlots.end())
                return std::nullopt;
            layout.sampledTextureSlots.push_back(slot);
            continue;
        }
        if (values[0] != GL_IMAGE_2D && values[0] != GL_IMAGE_3D) return std::nullopt;
        const auto kind = values[0] == GL_IMAGE_3D ? TextureKind::ThreeD : TextureKind::TwoD;
        const auto matches = [binding](const auto& item) {
            return item.binding == static_cast<std::uint32_t>(binding);
        };
        const auto slot = std::find_if(desc.storageImages.begin(), desc.storageImages.end(), matches);
        if (slot == desc.storageImages.end() || slot->kind != kind ||
            std::any_of(layout.storageImages.begin(), layout.storageImages.end(), matches)) return std::nullopt;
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
    return std::make_unique<OpenGLShader>(*this, debugName);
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
    buffer->storage.assign(memory_, StorageClass::Buffer, desc.byteSize);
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
            return !supportsStorageImageFormat(image.format, image.kind);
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

void OpenGLRenderContext::restoreFragmentStorageBindings(const std::vector<FragmentStorageBinding>& bindings) {
    if (bindings.empty()) return;
    GLint genericBinding = 0;
    glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING, &genericBinding);
    for (const auto& binding : bindings) {
        if (binding.previousSize > 0) {
            glBindBufferRange(GL_SHADER_STORAGE_BUFFER, binding.slot, binding.previousName,
                static_cast<GLintptr>(binding.previousOffset), static_cast<GLsizeiptr>(binding.previousSize));
        } else {
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, binding.slot, binding.previousName);
        }
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, static_cast<GLuint>(genericBinding));
}

bool OpenGLRenderContext::bindFragmentStorageBuffers(const std::vector<StorageBufferBinding>& bindings) {
    if (passStates_.empty()) return false;
    const auto capabilities = computeCapabilities();
    if (!capabilities || !maxFragmentStorageBuffers() || !validStorageBufferBindings(*capabilities, bindings)) return false;
    std::vector<GLuint> names;
    std::vector<FragmentStorageBinding> previous;
    names.reserve(bindings.size());
    previous.reserve(bindings.size());
    for (const auto& binding : bindings) {
        const auto name = bufferName(*binding.buffer);
        if (!name) return false;
        names.push_back(name);
        GLint oldName = 0;
        GLint64 oldOffset = 0, oldSize = 0;
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, binding.binding, &oldName);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_START, binding.binding, &oldOffset);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_SIZE, binding.binding, &oldSize);
        previous.push_back({binding.binding, static_cast<GLuint>(oldName), oldOffset, oldSize, binding.range.byteSize});
    }
    GLint genericBinding = 0;
    glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING, &genericBinding);
    if (!checkErrors("OpenGL fragment storage snapshot")) return false;
    auto& saved = passStates_.back().fragmentStorage;
    saved.reserve(saved.size() + previous.size());
    for (std::size_t index = 0; index < bindings.size(); ++index) {
        const auto& binding = bindings[index];
        glBindBufferRange(GL_SHADER_STORAGE_BUFFER, binding.binding, names[index],
            static_cast<GLintptr>(binding.range.offset), static_cast<GLsizeiptr>(binding.range.byteSize));
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, static_cast<GLuint>(genericBinding));
    if (!checkErrors("OpenGL fragment storage bindings")) {
        restoreFragmentStorageBindings(previous);
        return false;
    }
    // 同一阶段重复绑定时仍保留宿主进入该阶段前的槽内容。
    for (const auto& binding : previous) {
        const auto existing = std::find_if(saved.begin(), saved.end(), [&](const auto& item) { return item.slot == binding.slot; });
        if (existing == saved.end()) saved.push_back(binding);
        else existing->byteSize = binding.byteSize;
    }
    return true;
}

bool OpenGLRenderContext::dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
    const std::array<std::uint32_t, 3>& groupCount) {
    return dispatch(pipeline, buffers, groupCount, {});
}

bool OpenGLRenderContext::dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
    const std::array<std::uint32_t, 3>& groupCount, const std::vector<ComputeImageBinding>& images) {
    return dispatch(pipeline, buffers, groupCount, images, {});
}

bool OpenGLRenderContext::dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
    const std::array<std::uint32_t, 3>& groupCount, const std::vector<ComputeImageBinding>& images,
    const std::vector<ComputeSampledTextureBinding>& sampledTextures) {
    const auto* compute = dynamic_cast<const OpenGLComputePipeline*>(&pipeline);
    if (!compute || &compute->owner != this || !glDispatchCompute || !passStates_.empty() ||
        (!images.empty() && !glBindImageTexture) ||
        (!sampledTextures.empty() && !glBindSampler) ||
        !validComputeDispatch(compute->capabilities, pipeline.layout(), buffers, groupCount, images, sampledTextures)) return false;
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
        GLboolean layered;
        OpenGLImageUnit previous;
    };
    std::vector<StorageImageState> imageStates;
    imageStates.reserve(images.size());
    for (const auto& image : images) {
        const auto name = textureName(image.texture, TextureUsage::Storage);
        if (!name) return false;
        const auto& slots = pipeline.layout().storageImages;
        const auto slot = std::find_if(slots.begin(), slots.end(), [&](const auto& candidate) { return candidate.binding == image.binding; });
        const GLboolean layered = slot->kind == TextureKind::ThreeD ? GL_TRUE : GL_FALSE;
        imageStates.push_back({name, imageNativeFormat(slot->format), imageAccess(slot->access), layered, {}});
    }

    struct SampledTextureState {
        GLuint name;
        GLint previousTexture = 0;
        GLint previousSampler = 0;
    };
    std::vector<SampledTextureState> sampleStates;
    sampleStates.reserve(sampledTextures.size());
    for (const auto& sample : sampledTextures) {
        const auto name = textureName(sample.texture, TextureUsage::Sampled);
        if (!name) return false;
        sampleStates.push_back({name});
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
    GLint previousActiveTexture = 0;
    if (!sampledTextures.empty()) {
        glGetIntegerv(GL_ACTIVE_TEXTURE, &previousActiveTexture);
        for (std::size_t i = 0; i < sampledTextures.size(); ++i) {
            const auto slot = sampledTextures[i].binding;
            glActiveTexture(GL_TEXTURE0 + slot);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &sampleStates[i].previousTexture);
            glGetIntegerv(GL_SAMPLER_BINDING, &sampleStates[i].previousSampler);
        }
        glActiveTexture(static_cast<GLenum>(previousActiveTexture));
    }
    if (!checkErrors("OpenGL compute binding snapshot")) return false;

    glUseProgram(compute->name);
    for (std::size_t i = 0; i < buffers.size(); ++i) {
        const auto& binding = buffers[i];
        glBindBufferRange(GL_SHADER_STORAGE_BUFFER, binding.binding, states[i].name,
            static_cast<GLintptr>(binding.range.offset), static_cast<GLsizeiptr>(binding.range.byteSize));
    }
    for (std::size_t i = 0; i < images.size(); ++i) {
        const auto& state = imageStates[i];
        // image3D 选中整个 mip，着色器以 Z 坐标访问各切片。
        glBindImageTexture(images[i].binding, state.name, static_cast<GLint>(images[i].subresource.mipLevel), state.layered, 0,
            state.access, state.format);
    }
    for (std::size_t i = 0; i < sampledTextures.size(); ++i) {
        const auto slot = sampledTextures[i].binding;
        glActiveTexture(GL_TEXTURE0 + slot);
        glBindTexture(GL_TEXTURE_2D, sampleStates[i].name);
        // 本次采样采用纹理描述中的采样器状态。宿主独立采样器在派发后恢复。
        glBindSampler(slot, 0);
    }
    const bool bound = checkErrors("OpenGL compute bindings");
    if (bound) glDispatchCompute(groupCount[0], groupCount[1], groupCount[2]);

    for (std::size_t i = 0; i < sampledTextures.size(); ++i) {
        const auto slot = sampledTextures[i].binding;
        glActiveTexture(GL_TEXTURE0 + slot);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(sampleStates[i].previousTexture));
        glBindSampler(slot, static_cast<GLuint>(sampleStates[i].previousSampler));
    }
    if (!sampledTextures.empty()) glActiveTexture(static_cast<GLenum>(previousActiveTexture));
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
