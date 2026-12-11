#pragma once

#include <Engine/Renderer/RenderTarget.h>
#include <algorithm>
#include <iostream>
#include <numeric>
#include <stdexcept>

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

    firstDispatch(*pipeline, forward, dataRange);
    require(context.transitionBuffer(*output, dataRange, BufferAccess::StorageWrite, BufferAccess::StorageRead) &&
        context.transitionBuffer(*input, dataRange, BufferAccess::StorageRead, BufferAccess::StorageWrite),
        "compute-to-compute buffer barriers failed");
    const std::vector<ComputeBufferBinding> backward{{0, output.get(), dataRange}, {3, input.get(), dataRange}};
    require(context.dispatch(*pipeline, backward, {3, 1, 1}) &&
        context.transitionBuffer(*input, dataRange, BufferAccess::StorageWrite, BufferAccess::HostRead) &&
        context.transitionBuffer(*output, dataRange, BufferAccess::StorageRead, BufferAccess::HostRead),
        "second dispatch or host read barriers failed");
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
