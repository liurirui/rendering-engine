#pragma once

#include <Engine/Assets/ShaderLibrary.h>
#include <Engine/Renderer/RenderGraph/RenderGraph.h>
#include <Engine/Renderer/RenderTarget.h>
#include <RHI/Shader.h>
#include <RHI/ShaderLayout.h>
#include <glm/geometric.hpp>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <thread>

namespace compute_test {
using namespace realtimerenderingengine;

inline void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

inline ComputePipelineDesc transformPipeline() {
    return {"tests/ssbo-transform", R"glsl(#version 430 core
layout(local_size_x = 8) in;
layout(std430, binding = 0) readonly buffer Input { uint values[]; } inputData;
layout(std430, binding = 3) writeonly buffer Output { uint values[]; } outputData;
void main() {
    uint index = gl_GlobalInvocationID.x;
    // 派发数量向上取整，末组中超出视图的线程不访问两个缓冲区。
    if (index >= uint(inputData.values.length()) || index >= uint(outputData.values.length())) return;
    outputData.values[index] = 3u * inputData.values[index] + 7u;
}
)glsl", {{0, BufferAccess::StorageRead}, {3, BufferAccess::StorageWrite}}};
}

template<class BeginFrame, class SubmitFrame, class ReadPixel>
void verifyComputeIndirectDraw(RenderContext& context, const ComputeCapabilities& capabilities, const char* backend,
    BeginFrame beginFrame, SubmitFrame submitFrame, ReadPixel readPixel) {
    const ComputePipelineDesc commandSource{"tests/indirect-command", R"glsl(#version 430 core
layout(local_size_x = 1) in;
layout(std430, binding = 0) writeonly buffer DrawCommand { uvec4 args; } commandData;
void main() { commandData.args = uvec4(3u, 1u, 0u, 0u); }
)glsl", {{0, BufferAccess::StorageWrite}}};
    const auto compute = context.createComputePipeline(commandSource);
    auto shader = context.createShader("tests/indirect-triangle");
    require(compute && shader && shader->compileAndReplace(R"glsl(#version 330 core
layout(location = 0) in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); }
)glsl", R"glsl(#version 330 core
layout(location = 0) out vec4 color;
void main() { color = vec4(0.25, 0.5, 0.75, 1.0); }
)glsl"), "indirect draw programs are unavailable");

    // 只有 GPU 生成命令后才会绘制覆盖目标的单个大三角形。
    constexpr float vertices[] = {-1.f, -1.f, 3.f, -1.f, -1.f, 3.f};
    GeometryDesc geometryDesc;
    geometryDesc.layout = {2 * sizeof(float), {{0, 2, 0}}};
    geometryDesc.vertexCount = 3;
    const auto triangle = context.createGeometry(geometryDesc, vertices);
    const auto offset = std::lcm(std::size_t{sizeof(std::uint32_t)}, static_cast<std::size_t>(capabilities.storageBufferOffsetAlignment));
    const BufferRange commandRange{offset, sizeof(DrawIndirectCommand)};
    const auto byteSize = offset + 2 * commandRange.byteSize;
    const std::vector<std::uint32_t> zeroCommands(byteSize / sizeof(std::uint32_t));
    const auto commands = context.createBuffer({byteSize, BufferUsage::Storage | BufferUsage::Indirect,
        BufferHostAccess::None, "tests/indirect-buffer"}, zeroCommands.data());
    const auto storageOnly = context.createBuffer({byteSize, BufferUsage::Storage, BufferHostAccess::None, "tests/not-indirect"});
    RenderTargetDesc targetDesc;
    targetDesc.debugName = "tests/indirect-target";
    targetDesc.width = 17;
    targetDesc.height = 13;
    targetDesc.colors.emplace_back();
    RenderTarget target(context, targetDesc);
    require(triangle && commands && storageOnly && target.isValid(), "indirect draw fixture is unavailable");

    RenderGraph graph;
    const auto arguments = graph.importBuffer("draw arguments", *commands);
    const auto color = graph.importTexture("draw output", *target.colorTexture());
    const auto exported = graph.exportTexture("indirect color", {color});
    graph.addPass("generate indirect command", {{arguments, BufferAccess::StorageWrite, commandRange}},
        [&](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            const std::vector<ComputeBufferBinding> bindings{{0, inputs.buffer(arguments, commandRange), commandRange}};
            return rhi->dispatch(*compute, bindings, {1, 1, 1}) ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    graph.addPass("consume indirect command", {{arguments, BufferAccess::IndirectRead, commandRange},
        RenderGraphResourceAccess::colorAttachment(color, target.framebuffer().colorAttachments.front())},
        [&](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            const auto* commandBuffer = inputs.buffer(arguments, commandRange);
            if (!commandBuffer || !rhi->beginRendering(target.framebuffer())) return RenderGraphPassResult::Failed;
            GraphicsPipeline pipeline;
            pipeline.shader = shader.get();
            pipeline.rasterizationState.cullMode = CullMode::None;
            rhi->setDepthStencilState({false, false});
            rhi->bindPipeline(pipeline);
            const bool rejected = !rhi->drawIndirect(*triangle, *storageOnly, offset) &&
                !rhi->drawIndirect(*triangle, *commandBuffer, offset + 1) &&
                !rhi->drawIndirect(*triangle, *commandBuffer, byteSize - sizeof(std::uint32_t));
            const bool drawn = rhi->drawIndirect(*triangle, *commandBuffer, offset);
            rhi->endRendering();
            return rejected && drawn ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    beginFrame();
    require(!context.drawIndirect(*triangle, *commands, offset), "indirect draw outside a graphics pass was accepted");
    require(graph.executeForOutputs(&context) && graph.exportedTexture(exported) == target.colorTexture() &&
        !graph.stats().failedPassCount && !graph.stats().skippedPassCount, "indirect graph did not publish its result");
    submitFrame();
    const glm::vec4 pixel = readPixel(*target.colorTexture(), 8, 6);
    require(glm::length(pixel - glm::vec4(.25f, .5f, .75f, 1.f)) < .00001f,
        "GPU-generated draw command did not produce the expected color");
    std::cout << backend << " indirect draw: offset=" << offset << ", rgba="
        << pixel.r << '/' << pixel.g << '/' << pixel.b << '/' << pixel.a << '\n';
}

template<class BeginFrame, class SubmitFrame, class ReadPixel>
void verifyComputeFragmentStorage(RenderContext& context, const ComputeCapabilities& capabilities, const char* backend,
    BeginFrame beginFrame, SubmitFrame submitFrame, ReadPixel readPixel) {
    constexpr std::uint32_t drawSlot = 3;
    const ComputePipelineDesc source{"tests/fragment-buffer-values", R"glsl(#version 430 core
layout(local_size_x = 1) in;
layout(std430, binding = 0) writeonly buffer First { vec4 stored; } firstData;
layout(std430, binding = 1) writeonly buffer Second { vec4 stored; } secondData;
void main() {
    firstData.stored = vec4(.25, .5, .75, 1);
    secondData.stored = vec4(.625, .125, .375, 1);
}
)glsl", {{0, BufferAccess::StorageWrite}, {1, BufferAccess::StorageWrite}}};
    const auto compute = context.createComputePipeline(source);
    auto shader = context.createShader("tests/fragment-buffer-draw");
    const auto vertex = R"glsl(#version 430 core
layout(location = 0) in vec2 position;
void main() { gl_Position = vec4(position, 0, 1); }
)glsl";
    require(context.maxFragmentStorageBuffers() && compute && shader && shader->compileAndReplace(vertex, R"glsl(#version 430 core
layout(location = 0) out vec4 color;
layout(std430, binding = 3) readonly buffer Values { vec4 stored; } data;
void main() { color = data.stored; }
)glsl"), "fragment storage fixture programs are unavailable");
    const auto* layout = shader->programLayout();
    require(layout && layout->fragmentStorageBuffers.size() == 1 &&
        layout->fragmentStorageBuffers.front().binding == drawSlot &&
        layout->fragmentStorageBuffers.front().minimumByteSize == sizeof(glm::vec4), "fragment storage reflection differs from GLSL");
    if (context.backend() == RenderBackend::Vulkan) {
        // 逻辑设备未启用 shaderFloat64。拒绝后，下方三次绘制仍使用已发布的程序。
        const auto revision = shader->programRevision();
        require(!shader->compileAndReplace(vertex, R"glsl(#version 430 core
layout(location = 0) out vec4 color;
layout(std430, binding = 3) readonly buffer Values { double stored; } data;
void main() { color = vec4(float(data.stored)); }
)glsl") && shader->programRevision() == revision && shader->programLayout() == layout,
            "Vulkan accepted an unenabled Float64 fragment storage shader or lost its previous program");
    }

    constexpr float vertices[] = {-1.f, -1.f, 3.f, -1.f, -1.f, 3.f};
    GeometryDesc geometryDesc;
    geometryDesc.layout = {2 * sizeof(float), {{0, 2, 0}}};
    geometryDesc.vertexCount = 3;
    const auto triangle = context.createGeometry(geometryDesc, vertices);
    const auto stride = std::lcm(sizeof(glm::vec4), static_cast<std::size_t>(capabilities.storageBufferOffsetAlignment));
    const BufferRange first{0, sizeof(glm::vec4)}, second{stride, sizeof(glm::vec4)};
    const auto data = context.createBuffer({stride + second.byteSize, BufferUsage::Storage, BufferHostAccess::None, "tests/fragment-data"});
    require(triangle && data, "could not create fragment storage fixtures");

    RenderTargetDesc targetDesc;
    targetDesc.debugName = "tests/fragment-storage-color";
    targetDesc.width = 5;
    targetDesc.height = 3;
    targetDesc.colors.emplace_back();
    RenderGraph graph;
    const auto input = graph.importBuffer("fragment data", *data);
    graph.addPass("compute writes fragment data", {{input, BufferAccess::StorageWrite, first},
        {input, BufferAccess::StorageWrite, second}}, [&](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
        const std::vector<ComputeBufferBinding> bindings{{0, inputs.buffer(input, first), first},
            {1, inputs.buffer(input, second), second}};
        return rhi->dispatch(*compute, bindings, {1, 1, 1}) ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
    });
    std::array<std::unique_ptr<RenderTarget>, 3> targets;
    for (std::size_t draw = 0; draw < targets.size(); ++draw) {
        auto& target = targets[draw];
        target = std::make_unique<RenderTarget>(context, targetDesc);
        require(target->isValid(), "could not allocate fragment storage output");
        const auto range = draw == 1 ? second : first;
        const auto output = graph.importTexture("fragment storage output", *target->colorTexture());
        graph.exportTexture("fragment storage color", {output});
        graph.addPass("fragment reads compute data", {{input, BufferAccess::FragmentStorageRead, range},
            RenderGraphResourceAccess::colorAttachment(output, target->framebuffer().colorAttachments.front())},
            [&, range, outputTarget = target.get()](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
                const auto* buffer = inputs.buffer(input, range);
                if (!buffer || !rhi->beginRendering(outputTarget->framebuffer())) return RenderGraphPassResult::Failed;
                const StorageBufferBinding valid{drawSlot, buffer, range};
                const bool rejected = !rhi->bindFragmentStorageBuffers({valid, valid}) &&
                    !rhi->bindFragmentStorageBuffers({{drawSlot, buffer, {data->desc().byteSize, range.byteSize}}});
                const bool bound = rhi->bindFragmentStorageBuffers({valid});
                if (bound) {
                    GraphicsPipeline pipeline;
                    pipeline.shader = shader.get();
                    pipeline.rasterizationState.cullMode = CullMode::None;
                    rhi->bindPipeline(pipeline);
                    rhi->setDepthStencilState({false, false});
                    rhi->draw(*triangle, 0, 3);
                }
                rhi->endRendering();
                return rejected && bound && rhi->checkErrors("fragment storage draw") ? RenderGraphPassResult::Success :
                    RenderGraphPassResult::Failed;
            });
    }

    beginFrame();
    require(!context.bindFragmentStorageBuffers({{drawSlot, data.get(), first}}), "fragment storage was bound outside a graphics pass");
    require(graph.executeForOutputs(&context) && !graph.stats().failedPassCount && !graph.stats().skippedPassCount,
        "fragment storage graph did not execute");
    submitFrame();

    // 三次绘制共用程序和缓冲区，第二次读取另一段，第三次再次使用第一段。
    const glm::vec4 colorA(.25f, .5f, .75f, 1.f), colorB(.625f, .125f, .375f, 1.f);
    for (std::size_t draw = 0; draw < targets.size(); ++draw) {
        const auto actual = readPixel(*targets[draw]->colorTexture(), 2, 1);
        require(glm::length(actual - (draw == 1 ? colorB : colorA)) < .001f, "fragment storage differed from its GPU-written range");
    }
    std::cout << backend << " compute to fragment storage: offsets 0/" << stride << "/0, red .25/.625/.25\n";
}

template<class BeginFrame, class SubmitFrame>
void verifyComputeFilePipeline(RenderContext& context, const char* backend, BeginFrame beginFrame, SubmitFrame submitFrame) {
    auto graphics = context.createShader("tests/glsl-version-preamble");
    const char* vertex = R"glsl(/* 文件头中不生效的 #version 999 core */
#version 330 core
void main() { gl_Position = vec4(0.0, 0.0, 0.0, 1.0); }
)glsl";
    const char* fragment = R"glsl(#version 330 core
layout(location = 0) out vec4 color;
void main() { color = vec4(1.0); }
)glsl";
    require(graphics && graphics->compileAndReplace(vertex, fragment), "GLSL version after a graphics file header was not recognized");

    struct TemporarySource {
        std::filesystem::path folder;
        std::filesystem::path file;
        std::filesystem::path valueFile;
        explicit TemporarySource(const char* backend) {
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            folder = std::filesystem::temp_directory_path() / (std::string("render-engine-compute-") + backend + '-' + std::to_string(stamp));
            require(std::filesystem::create_directory(folder), "could not create the temporary compute shader directory");
            file = folder / "write.comp";
            valueFile = folder / "value.glsl";
        }
        ~TemporarySource() {
            std::error_code error;
            std::filesystem::remove(file, error);
            std::filesystem::remove(valueFile, error);
            std::filesystem::remove(folder, error);
        }
    } source(backend);
    const auto writeValue = [&](std::uint32_t value) {
        std::ofstream output(source.valueFile, std::ios::binary);
        output << "#define TEST_VALUE " << value << "u\n";
        output.close();
        require(static_cast<bool>(output), "could not write the compute include");
    };
    const auto writeSource = [&](std::uint32_t value) {
        writeValue(value);
        std::ofstream output(source.file, std::ios::binary);
        output << "/* 文件头中不生效的 #version 999 core */\r\n// 第一条指令之前允许有注释。\r\n\r\n"
            "\t#version 430 core\r\n#include \"value.glsl\"\n" << R"glsl(
layout(local_size_x = GROUP_WIDTH) in;
layout(std430, binding = 0) writeonly buffer Output { uint value; } outputData;
void main() {
    if (gl_LocalInvocationIndex == 0u) outputData.value = TEST_VALUE;
}
)glsl";
        output.close();
        require(static_cast<bool>(output), "could not write the temporary compute shader");
    };

    ShaderLibrary library(context);
    library.setRootPath(source.folder.string());
    const std::string name = "tests/compute-file";
    require(library.registerComputePass(name, {"write.comp", {{0, BufferAccess::StorageWrite}}}), "compute stage registration failed");
    const ShaderHandle standard(name, {"GROUP_WIDTH 8", "TEST_VARIANT 1"});
    const ShaderHandle alternate(name, {"GROUP_WIDTH 4"});
    writeSource(7);
    const auto original = library.getComputePass(standard);
    const auto narrower = library.getComputePass(alternate);
    require(original && original->layout().localSize[0] == 8 && narrower && narrower->layout().localSize[0] == 4 &&
        original == library.getComputePass(ShaderHandle(name, {"TEST_VARIANT 1", "GROUP_WIDTH 8", "TEST_VARIANT 1"})),
        "compute shader variants did not match normalized macros");

    require(std::filesystem::remove(source.file), "could not stage the missing compute shader");
    library.requestReload();
    library.updateHotReload();
    require(library.getComputePass(standard) == original && library.getComputePass(alternate) == narrower,
        "missing compute source did not preserve the pipeline variants");
    writeSource(41);
    require(library.registerComputePass(name, {"write.comp", {{1, BufferAccess::StorageWrite}}}) &&
        library.getComputePass(standard) == original, "rejected compute layout did not preserve the previous pipeline");
    require(library.registerComputePass(name, {"write.comp", {{0, BufferAccess::StorageWrite}}}), "compute stage repair registration failed");
    library.updateHotReload(true);
    const auto reloaded = library.getComputePass(standard);
    require(reloaded && reloaded != original, "the restored compute source did not publish a new pipeline");

    writeValue(53);
    std::this_thread::sleep_for(std::chrono::milliseconds(510));
    library.updateHotReload();
    const auto latest = library.getComputePass(standard);
    require(latest && latest != reloaded, "editing only the compute include did not recompile the variant");

    // 同一缓冲区按顺序写入两个管线快照的常量，最后应读回 include 中的 53。
    const BufferRange range{0, 4 * sizeof(std::uint32_t)};
    const auto buffer = context.createBuffer({range.byteSize, BufferUsage::Storage, BufferHostAccess::Readback, "tests/compute-reload"});
    require(buffer != nullptr, "compute reload storage buffer allocation failed");
    const std::vector<ComputeBufferBinding> bindings{{0, buffer.get(), range}};
    beginFrame();
    require(context.dispatch(*original, bindings, {1, 1, 1}) &&
        context.transitionBuffer(*buffer, range, BufferAccess::StorageWrite, BufferAccess::StorageWrite) &&
        context.dispatch(*latest, bindings, {1, 1, 1}) &&
        context.transitionBuffer(*buffer, range, BufferAccess::StorageWrite, BufferAccess::HostRead),
        "compute reload dispatch or write-to-write barrier failed");
    submitFrame();
    std::uint32_t result = 0;
    require(context.readBuffer(*buffer, {0, sizeof(result)}, &result) && result == 53,
        "reloaded compute pipeline did not produce the new output");
    std::cout << backend << " compute shader reload: retained 2 variants, new output=" << result << '\n';
}

template<class BeginFrame, class SubmitFrame, class FirstDispatch>
void verifyStorageSequence(RenderContext& context, const ComputeCapabilities& capabilities, const char* backend,
    BeginFrame beginFrame, SubmitFrame submitFrame, FirstDispatch firstDispatch) {
    auto pipelineDesc = transformPipeline();
    auto pipeline = context.createComputePipeline(pipelineDesc);
    require(pipeline && pipeline->layout().localSize == std::array<std::uint32_t, 3>{8, 1, 1} &&
        pipeline->layout().storageBuffers.size() == 2, "compute pipeline or reflection is invalid");
    pipelineDesc.storageBuffers[1].binding = 2;
    require(!context.createComputePipeline(pipelineDesc), "unmatched shader storage binding was accepted");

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
    if (context.backend() == RenderBackend::Vulkan) {
        require(!context.dispatch(*pipeline, forward, {3, 1, 1}), "compute dispatch outside a Vulkan frame was accepted");
    }
    beginFrame();
    auto invalid = forward;
    invalid[0].range.offset = whole.byteSize;
    require(!context.dispatch(*pipeline, invalid, {3, 1, 1}), "out-of-range SSBO binding was accepted");
    invalid = forward;
    ++invalid[0].range.offset;
    if (capabilities.storageBufferOffsetAlignment > 1) {
        require(!context.dispatch(*pipeline, invalid, {3, 1, 1}), "misaligned SSBO offset was accepted");
    }
    invalid = forward;
    invalid[1].binding = 0;
    require(!context.dispatch(*pipeline, invalid, {3, 1, 1}) && !context.dispatch(*pipeline, forward, {0, 1, 1}),
        "invalid compute bindings or group count were accepted");

    RenderTargetDesc targetDesc;
    targetDesc.debugName = "tests/compute-inside-graphics";
    targetDesc.width = targetDesc.height = 4;
    targetDesc.colors.emplace_back();
    RenderTarget target(context, targetDesc);
    require(target.isValid() && context.beginRendering(target.framebuffer()), "graphics pass fixture unavailable");
    const bool dispatchedInsideGraphics = context.dispatch(*pipeline, forward, {3, 1, 1});
    context.endRendering();
    require(!dispatchedInsideGraphics, "dispatch inside a graphics pass was accepted");

    RenderGraph graph;
    const auto inputHandle = graph.importBuffer("SSBO input", *input, dataRange, BufferAccess::Undefined);
    const auto outputHandle = graph.importBuffer("SSBO output", *output);
    require(inputHandle.isValid() && outputHandle.isValid(), "could not import the compute fixture buffers");
    graph.addPass("first sequence transform", {{inputHandle, BufferAccess::StorageRead, dataRange},
        {outputHandle, BufferAccess::StorageWrite, dataRange}}, [&](RenderContext*, const RenderGraphPassInputs& inputs) {
        const std::vector<ComputeBufferBinding> bindings{{0, inputs.buffer(inputHandle, dataRange), dataRange},
            {3, inputs.buffer(outputHandle, dataRange), dataRange}};
        firstDispatch(*pipeline, bindings, dataRange);
        return RenderGraphPassResult::Success;
    });
    graph.addPass("second sequence transform", {{outputHandle, BufferAccess::StorageRead, dataRange},
        {inputHandle, BufferAccess::StorageWrite, dataRange}}, [&](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
        const std::vector<ComputeBufferBinding> bindings{{0, inputs.buffer(outputHandle, dataRange), dataRange},
            {3, inputs.buffer(inputHandle, dataRange), dataRange}};
        return rhi->dispatch(*pipeline, bindings, {3, 1, 1}) ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
    });
    graph.addPass("sequence readback", {{inputHandle, BufferAccess::HostRead, dataRange},
        {outputHandle, BufferAccess::HostRead, dataRange}}, [](RenderContext*) { return RenderGraphPassResult::Success; },
        RenderGraphPassPurpose::SideEffect);
    require(graph.executeForOutputs(&context) && graph.stats().failedPassCount == 0 && graph.stats().skippedPassCount == 0 &&
        graph.stats().culledPassCount == 0, "the compute buffer graph did not reach the readback pass");
    if (context.backend() == RenderBackend::Vulkan) {
        std::uint32_t unsubmitted = 0;
        require(!context.readBuffer(*input, {offset, sizeof(unsubmitted)}, &unsubmitted), "unsubmitted Vulkan readback was accepted");
    }
    pipeline.reset(); // 录制时释放管线，延迟后端仍须持有本帧引用的 Vulkan 对象。
    submitFrame();

    std::vector<std::uint32_t> result(initial.size()), intermediate(count);
    require(context.readBuffer(*input, whole, result.data()) && context.readBuffer(*output, dataRange, intermediate.data()),
        "SSBO values could not be read");
    for (std::size_t i = 0; i < result.size(); ++i) {
        // 夹具从 0..16 开始，每次变换将输入乘以 3 并加 7，两个范围外保留哨兵。
        const auto expected = i >= first && i < first + count ? static_cast<std::uint32_t>(9 * (i - first) + 28) : sentinel;
        require(result[i] == expected, "sequence transform did not match the CPU formula or touched a guard");
    }
    for (std::size_t i = 0; i < intermediate.size(); ++i) {
        require(intermediate[i] == 3 * i + 7, "buffer most recently read by compute did not match the intermediate sequence");
    }
    require(context.checkErrors("SSBO regression"), "unexpected compute error");
    std::cout << backend << " SSBO: 17 values, first=" << result[first] << ", last=" << result[first + count - 1]
        << ", intermediate=" << intermediate.front() << '/' << intermediate.back()
        << ", offset alignment=" << capabilities.storageBufferOffsetAlignment << '\n';
}
} // 命名空间 compute_test 结束
