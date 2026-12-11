#pragma once

#include "compute_buffer_fixture.h"
#include <Engine/Renderer/RenderGraph/RenderGraph.h>

namespace compute_test {

template<class BeginFrame, class SubmitFrame>
void verifyStorageVolume(RenderContext& context, const char* backend, BeginFrame beginFrame, SubmitFrame submitFrame) {
    constexpr auto imageFormat = TextureFormat::RGBA32_Float;
    constexpr auto volumeKind = TextureKind::ThreeD;
    require(context.supportsStorageImageFormat(imageFormat, volumeKind), "RGBA32F 3D storage images are unavailable");
    const ComputePipelineDesc generateDesc{"tests/storage-volume-generate", R"glsl(#version 430 core
layout(local_size_x = 2, local_size_y = 2, local_size_z = 2) in;
layout(rgba32f, binding = 1) writeonly uniform image3D volume;
void main() {
    ivec3 p = ivec3(gl_GlobalInvocationID);
    ivec3 extent = imageSize(volume);
    if (any(greaterThanEqual(p, extent))) return;
    // 每个通道分别编码局部坐标及视图深度，用来发现切片混叠和 mip 绑错。
    imageStore(volume, p, vec4(vec3(p) / 8.0, float(extent.z)));
}
)glsl", {}, {{1, imageFormat, TextureAccess::StorageWrite, volumeKind}}};
    const ComputePipelineDesc rewriteDesc{"tests/storage-volume-rewrite", R"glsl(#version 430 core
layout(local_size_x = 2, local_size_y = 2, local_size_z = 2) in;
layout(rgba32f, binding = 1) uniform image3D volume;
void main() {
    ivec3 p = ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(p, imageSize(volume)))) return;
    imageStore(volume, p, imageLoad(volume, p) + vec4(0.0, 0.0, .5, 0.0));
}
)glsl", {}, {{1, imageFormat, TextureAccess::StorageReadWrite, volumeKind}}};
    const ComputePipelineDesc copyDesc{"tests/storage-volume-read", R"glsl(#version 430 core
layout(local_size_x = 2, local_size_y = 2, local_size_z = 2) in;
layout(rgba32f, binding = 1) readonly uniform image3D baseMip;
layout(rgba32f, binding = 2) readonly uniform image3D nextMip;
layout(std430, binding = 0) writeonly buffer Readback { vec4 voxels[]; } outputData;
int indexOf(ivec3 p, ivec3 extent) { return p.x + extent.x * (p.y + extent.y * p.z); }
void main() {
    ivec3 p = ivec3(gl_GlobalInvocationID);
    ivec3 baseSize = imageSize(baseMip);
    ivec3 nextSize = imageSize(nextMip);
    int baseCount = baseSize.x * baseSize.y * baseSize.z;
    if (all(lessThan(p, baseSize))) outputData.voxels[indexOf(p, baseSize)] = imageLoad(baseMip, p);
    if (all(lessThan(p, nextSize))) outputData.voxels[baseCount + indexOf(p, nextSize)] = imageLoad(nextMip, p);
}
)glsl", {{0, BufferAccess::StorageWrite}},
        {{1, imageFormat, TextureAccess::StorageRead, volumeKind}, {2, imageFormat, TextureAccess::StorageRead, volumeKind}}};
    const auto generate = context.createComputePipeline(generateDesc);
    const auto rewrite = context.createComputePipeline(rewriteDesc);
    const auto copy = context.createComputePipeline(copyDesc);
    require(generate && rewrite && copy && generate->layout().storageImages.front().kind == volumeKind &&
        generate->layout().localSize == std::array<std::uint32_t, 3>{2, 2, 2}, "3D image reflection is invalid");
    auto wrongPipeline = generateDesc;
    wrongPipeline.storageImages[0].kind = TextureKind::TwoD;
    require(!context.createComputePipeline(wrongPipeline), "3D GLSL image accepted a 2D descriptor");

    TextureDesc desc;
    desc.debugName = "tests/storage-volume";
    desc.width = desc.height = desc.depth = 4;
    desc.mipLevels = 2;
    desc.kind = volumeKind;
    desc.format = imageFormat;
    desc.usage = TextureUsage::Storage;
    auto invalid = desc;
    invalid.depth = 0;
    require(!context.createTexture(invalid), "zero depth produced a 3D texture");
    invalid = desc;
    invalid.samples = 4;
    require(!context.createTexture(invalid), "multisampled 3D storage was accepted");
    invalid = desc;
    invalid.kind = TextureKind::TwoD;
    invalid.depth = 1;
    auto image2D = context.createTexture(invalid);
    require(image2D != nullptr, "could not allocate the incompatible 2D binding probe");

    const auto verify = [&](const Texture2D& volume) {
        const auto voxelCount = [](const glm::uvec3& extent) { return extent.x * extent.y * extent.z; };
        const glm::uvec3 base{volume.width(), volume.height(), volume.depth()};
        const glm::uvec3 next{mipExtent(base.x, 1), mipExtent(base.y, 1), mipExtent(base.z, 1)};
        std::vector<glm::vec4> actual(voxelCount(base) + voxelCount(next));
        const BufferRange range{0, actual.size() * sizeof(glm::vec4)};
        const auto readback = context.createBuffer({range.byteSize, BufferUsage::Storage, BufferHostAccess::Readback, "tests/volume-voxels"});
        require(readback != nullptr, "could not allocate 3D storage readback buffer");
        const auto groups = [](const glm::uvec3& extent) {
            return std::array<std::uint32_t, 3>{extent.x / 2 + 1, extent.y / 2 + 1, extent.z / 2 + 1};
        };

        RenderGraph graph;
        const auto texture = graph.importTexture("volume", volume);
        const auto output = graph.importBuffer("readback", *readback);
        const TextureSubresource mip0{0, 0}, mip1{1, 0};
        const TextureSubresourceRange bothMips{0, 2, 0, 1}, secondMip{1, 1, 0, 1};
        graph.addPass("write 3D volume", {{texture, TextureAccess::StorageWrite, bothMips}},
            [&](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
                const auto* level = inputs.storageImage(texture, mip0);
                const TextureSubresourceRange firstMip{0, 1, 0, 1};
                const bool acceptedColor = rhi->transitionTexture(volume, TextureAccess::ColorAttachment, firstMip);
                const bool acceptedSample = rhi->transitionTexture(volume, TextureAccess::ShaderSample, firstMip);
                if (acceptedColor || acceptedSample) {
                    std::cout << backend << " storage-only 3D texture accepted color/sample=" << acceptedColor << '/' << acceptedSample << '\n';
                    return RenderGraphPassResult::Failed;
                }
                if (inputs.storageImage(texture, {0, 1}) || rhi->dispatch(*generate, {}, groups(base), {{1, level, {0, 1}}}) ||
                    rhi->dispatch(*generate, {}, groups(base), {{1, level, {2, 0}}}) ||
                    rhi->dispatch(*generate, {}, groups(base), {{1, image2D.get(), mip0}})) return RenderGraphPassResult::Failed;
                return rhi->dispatch(*generate, {}, groups(base), {{1, level, mip0}}) &&
                    rhi->dispatch(*generate, {}, groups(next), {{1, inputs.storageImage(texture, mip1), mip1}})
                    ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
            });
        graph.addPass("rewrite one 3D mip", {{texture, TextureAccess::StorageReadWrite, secondMip}},
            [&](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
                if (inputs.storageImage(texture, mip0)) return RenderGraphPassResult::Failed;
                return rhi->dispatch(*rewrite, {}, groups(next), {{1, inputs.storageImage(texture, mip1), mip1}})
                    ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
            });
        graph.addPass("copy 3D voxels", {{texture, TextureAccess::StorageRead, bothMips}, {output, BufferAccess::StorageWrite, range}},
            [&](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
                return rhi->dispatch(*copy, {{0, inputs.buffer(output, range), range}}, groups(base),
                    {{1, inputs.storageImage(texture, mip0), mip0}, {2, inputs.storageImage(texture, mip1), mip1}})
                    ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
            });
        graph.addPass("prepare volume readback", {{output, BufferAccess::HostRead, range}},
            [](RenderContext*) { return RenderGraphPassResult::Success; }, RenderGraphPassPurpose::SideEffect);
        beginFrame();
        require(graph.executeForOutputs(&context) && !graph.stats().failedPassCount && !graph.stats().skippedPassCount,
            "3D storage frame graph could not execute all volume passes");
        submitFrame();
        require(context.readBuffer(*readback, range, actual.data()), "could not read 3D storage results");

        std::size_t offset = 0;
        const auto compareMip = [&](const glm::uvec3& extent, float zOffset) {
            for (unsigned z = 0; z < extent.z; ++z) {
                for (unsigned y = 0; y < extent.y; ++y) {
                    for (unsigned x = 0; x < extent.x; ++x) {
                        const glm::vec4 expected{x / 8.f, y / 8.f, z / 8.f + zOffset, float(extent.z)};
                        require(actual[offset++] == expected, "3D storage returned an incorrect voxel or mip address");
                    }
                }
            }
        };
        compareMip(base, 0.f);
        compareMip(next, .5f);
        std::cout << backend << " 3D storage " << base.x << 'x' << base.y << 'x' << base.z << " -> "
                  << next.x << 'x' << next.y << 'x' << next.z << ", exact voxels=" << actual.size() << '\n';
    };

    auto volume = context.createTexture(desc);
    require(volume != nullptr, "4x4x4 volume could not allocate");
    verify(*volume);
    verify(*volume);
    desc.width = 3;
    desc.height = 2;
    desc.depth = 5;
    volume = context.createTexture(desc);
    require(volume != nullptr, "resized 3D volume could not allocate");
    verify(*volume);
}

} // 命名空间 compute_test 结束
