#include <Engine/Base/Logger.h>
#include <Engine/RHI/OpenGL/OpenGLRenderContext.h>
#include <Engine/Renderer/RenderTarget.h>
#include <glad.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <algorithm>
#include <iostream>
#include <memory>
#include <numeric>
#include <stdexcept>

namespace {
using namespace realtimerenderingengine;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

constexpr char transformSource[] = R"glsl(#version 430 core
layout(local_size_x = 8) in;
layout(std430, binding = 0) readonly buffer Input { uint values[]; } inputData;
layout(std430, binding = 3) writeonly buffer Output { uint values[]; } outputData;
void main() {
    uint index = gl_GlobalInvocationID.x;
    // 派发数量向上取整，末组中超出视图的线程不访问两个缓冲区。
    if (index >= uint(inputData.values.length()) || index >= uint(outputData.values.length())) return;
    outputData.values[index] = 3u * inputData.values[index] + 7u;
}
)glsl";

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

    require(context.dispatch(pipeline, bindings, {3, 1, 1}) && bindingsRestored(),
        "successful dispatch did not preserve the host SSBO state");
}

void verifyStorageBuffer(OpenGLRenderContext& context, const ComputeCapabilities& capabilities) {
    ComputePipelineDesc pipelineDesc{"tests/ssbo-transform", transformSource,
        {{0, BufferAccess::StorageRead}, {3, BufferAccess::StorageWrite}}};
    const auto pipeline = context.createComputePipeline(pipelineDesc);
    require(pipeline && pipeline->layout().localSize == std::array<std::uint32_t, 3>{8, 1, 1} &&
        pipeline->layout().storageBuffers.size() == 2, "compute pipeline or reflection is invalid");
    pipelineDesc.storageBuffers[1].binding = 2;
    require(!context.createComputePipeline(pipelineDesc), "unmatched shader storage binding was accepted");
    pipelineDesc.storageBuffers[1].binding = 3;

    constexpr std::size_t count = 17;
    constexpr std::uint32_t sentinel = 0xba987654u;
    const auto offset = std::lcm(std::size_t{sizeof(std::uint32_t)}, static_cast<std::size_t>(capabilities.storageBufferOffsetAlignment));
    const auto first = offset / sizeof(std::uint32_t);
    std::vector<std::uint32_t> initial(first + count + 2, sentinel);
    std::iota(initial.begin() + first, initial.begin() + first + count, 0u);
    const BufferRange dataRange{offset, count * sizeof(std::uint32_t)};
    const BufferRange whole{0, initial.size() * sizeof(std::uint32_t)};
    BufferDesc bufferDesc{whole.byteSize, BufferUsage::Storage, BufferHostAccess::Readback, "tests/ssbo-input"};
    auto input = context.createBuffer(bufferDesc, initial.data());
    std::fill(initial.begin(), initial.end(), sentinel);
    bufferDesc.debugName = "tests/ssbo-output";
    auto output = context.createBuffer(bufferDesc, initial.data());
    require(input && output, "SSBO fixture buffers unavailable");

    const std::vector<ComputeBufferBinding> forward{{0, input.get(), dataRange}, {3, output.get(), dataRange}};
    auto invalid = forward;
    invalid[0].range.offset = whole.byteSize;
    require(!context.dispatch(*pipeline, invalid, {3, 1, 1}), "out-of-range SSBO binding was accepted");
    invalid = forward;
    ++invalid[0].range.offset;
    if (capabilities.storageBufferOffsetAlignment > 1)
        require(!context.dispatch(*pipeline, invalid, {3, 1, 1}), "misaligned SSBO offset was accepted");
    invalid = forward;
    invalid[1].binding = 0;
    require(!context.dispatch(*pipeline, invalid, {3, 1, 1}) && !context.dispatch(*pipeline, forward, {0, 1, 1}),
        "invalid compute bindings or group count were accepted");

    const auto dispatchEntryPoint = glad_glDispatchCompute;
    glad_glDispatchCompute = nullptr;
    const bool reportsUnavailable = !context.computeCapabilities() && !context.createComputePipeline(pipelineDesc);
    glad_glDispatchCompute = dispatchEntryPoint;
    require(reportsUnavailable, "missing compute entry point did not disable compute capability");
    RenderTargetDesc targetDesc;
    targetDesc.debugName = "tests/compute-inside-graphics";
    targetDesc.width = targetDesc.height = 4;
    targetDesc.colors.emplace_back();
    RenderTarget target(context, targetDesc);
    require(target.isValid() && context.beginRendering(target.framebuffer()), "graphics pass fixture unavailable");
    const bool dispatchedInsideGraphics = context.dispatch(*pipeline, forward, {3, 1, 1});
    context.endRendering();
    require(!dispatchedInsideGraphics, "dispatch inside a graphics pass was accepted");

    verifyHostBindings(context, *pipeline, forward, dataRange);
    require(context.transitionBuffer(*output, dataRange, BufferAccess::StorageWrite, BufferAccess::StorageRead) &&
        context.transitionBuffer(*input, dataRange, BufferAccess::StorageRead, BufferAccess::StorageWrite),
        "compute-to-compute buffer barriers failed");
    const std::vector<ComputeBufferBinding> backward{{0, output.get(), dataRange}, {3, input.get(), dataRange}};
    require(context.dispatch(*pipeline, backward, {3, 1, 1}) &&
        context.transitionBuffer(*input, dataRange, BufferAccess::StorageWrite, BufferAccess::HostRead),
        "second dispatch or host read barrier failed");

    std::vector<std::uint32_t> result(initial.size());
    require(context.readBuffer(*input, whole, result.data()), "SSBO result could not be read");
    for (std::size_t i = 0; i < result.size(); ++i) {
        const auto expected = i >= first && i < first + count ? static_cast<std::uint32_t>(9 * (i - first) + 28) : sentinel;
        require(result[i] == expected, "sequence transform did not match the CPU formula or touched a guard");
    }
    require(context.checkErrors("OpenGL SSBO regression"), "unexpected OpenGL compute error");
    std::cout << "OpenGL SSBO: 17 values, first=" << result[first] << ", last=" << result[first + count - 1]
        << ", offset alignment=" << capabilities.storageBufferOffsetAlignment << '\n';
}
}

int main() {
    if (!glfwInit()) return 1;
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    std::unique_ptr<GLFWwindow, decltype(&glfwDestroyWindow)> window(
        glfwCreateWindow(32, 32, "OpenGL compute regression", nullptr, nullptr), glfwDestroyWindow);
    if (!window) {
        std::cout << "OpenGL 4.3 context unavailable\n";
        glfwTerminate();
        return 77;
    }
    glfwMakeContextCurrent(window.get());
    Logger::Initialize("logs/compute-regression", false);
    int result = 0;
    unsigned debugErrors = 0;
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
        if (const auto capabilities = context.computeCapabilities()) verifyStorageBuffer(context, *capabilities);
        else {
            std::cout << "OpenGL compute pipeline capability unavailable\n";
            result = 77;
        }
        require(debugErrors == 0, "unexpected OpenGL debug errors in SSBO regression");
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
