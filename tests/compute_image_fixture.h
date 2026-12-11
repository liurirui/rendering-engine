#pragma once

#include "compute_buffer_fixture.h"

namespace compute_test {

template<class BeginFrame, class SubmitFrame>
void verifyUploadedStorageMips(RenderContext& context, const char* backend, BeginFrame beginFrame, SubmitFrame submitFrame) {
    TextureDesc desc;
    desc.debugName = "tests/uploaded-storage-mips";
    desc.width = desc.height = 4;
    desc.mipLevels = 3;
    desc.format = TextureFormat::RGBA32_Float;
    desc.usage = TextureUsage::Storage;
    std::array<glm::vec4, 16> pixels;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            // 每个 2×2 象限分别为 1/8、2/8、3/8、4/8，末级是四个象限的均值。
            pixels[y * 4 + x] = {(1 + x / 2 + 2 * (y / 2)) / 8.f, 0.25f, 0.5f, 1.f};
        }
    }
    const TextureUpload2D upload{pixels.data(), sizeof(pixels)};
    const auto image = context.createTexture(desc, &upload);
    require(image != nullptr, "upload of a storage-only mipmapped image failed");
    const ComputePipelineDesc copyDesc{"tests/storage-upload-read", R"glsl(#version 430 core
layout(local_size_x = 1) in;
layout(rgba32f, binding = 2) readonly uniform image2D quadrantMip;
layout(rgba32f, binding = 3) readonly uniform image2D averageMip;
layout(std430, binding = 0) writeonly buffer Result { vec4 values[2]; } outputData;
void main() {
    outputData.values[0] = imageLoad(quadrantMip, ivec2(1, 1));
    outputData.values[1] = imageLoad(averageMip, ivec2(0, 0));
}
)glsl", {{0, BufferAccess::StorageWrite}}, {{2, desc.format, TextureAccess::StorageRead}, {3, desc.format, TextureAccess::StorageRead}}};
    const auto copy = context.createComputePipeline(copyDesc);
    std::array<glm::vec4, 2> values{};
    const BufferRange range{0, sizeof(values)};
    const auto result = context.createBuffer({range.byteSize, BufferUsage::Storage, BufferHostAccess::Readback, "tests/mip-values"});
    require(copy && result, "storage mip readback resources are unavailable");
    beginFrame();
    require(context.transitionTexture(*image, TextureAccess::StorageRead, {1, 2, 0, 1}) &&
        context.dispatch(*copy, {{0, result.get(), range}}, {1, 1, 1}, {{2, image.get(), {1, 0}}, {3, image.get(), {2, 0}}}) &&
        context.transitionBuffer(*result, range, BufferAccess::StorageWrite, BufferAccess::HostRead),
        "could not read the generated storage mips into an SSBO");
    submitFrame();
    require(context.readBuffer(*result, range, values.data()) &&
        glm::length(values[0] - glm::vec4(.5f, .25f, .5f, 1.f)) < .00001f &&
        glm::length(values[1] - glm::vec4(.3125f, .25f, .5f, 1.f)) < .00001f,
        "the uploaded storage-only image produced incorrect mip values");
    std::cout << backend << " uploaded storage mips: R=" << values[0].r << '/' << values[1].r << '\n';
}

template<class BeginFrame, class SubmitFrame, class ReadPixel>
void verifyStorageImageGraph(RenderContext& context, const char* backend, BeginFrame beginFrame, SubmitFrame submitFrame, ReadPixel readPixel) {
    require(context.supportsStorageImageFormat(TextureFormat::RGBA32_Float), "RGBA32F storage images are unavailable");
    const ComputePipelineDesc generateDesc{"tests/storage-image-generate", R"glsl(#version 430 core
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba32f, binding = 2) writeonly uniform image2D destination;
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    // 非整组大小以图像视图尺寸做边界判断。
    if (any(greaterThanEqual(p, imageSize(destination)))) return;
    imageStore(destination, p, vec4(vec2(p) / 32.0, 0.25, 1.0));
}
)glsl", {}, {{2, TextureFormat::RGBA32_Float, TextureAccess::StorageWrite}}};
    const ComputePipelineDesc rewriteDesc{"tests/storage-image-rewrite", R"glsl(#version 430 core
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba32f, binding = 2) uniform image2D destination;
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, imageSize(destination)))) return;
    imageStore(destination, p, imageLoad(destination, p) + vec4(0.125, 0.0, 0.25, 0.0));
}
)glsl", {}, {{2, TextureFormat::RGBA32_Float, TextureAccess::StorageReadWrite}}};
    const auto generate = context.createComputePipeline(generateDesc);
    const auto rewrite = context.createComputePipeline(rewriteDesc);
    require(generate && rewrite && generate->layout().storageImages.size() == 1 &&
        generate->layout().localSize == std::array<std::uint32_t, 3>{8, 8, 1}, "storage image reflection is invalid");
    auto wrongPipeline = generateDesc;
    wrongPipeline.storageImages.front().binding = 1;
    require(!context.createComputePipeline(wrongPipeline), "an unmatched image unit was accepted");
    if (context.backend() == RenderBackend::Vulkan) {
        wrongPipeline = generateDesc;
        wrongPipeline.storageImages.front().format = TextureFormat::RGBA8_UNorm;
        require(!context.createComputePipeline(wrongPipeline), "Vulkan accepted a format inconsistent with the SPIR-V image");
        wrongPipeline = generateDesc;
        wrongPipeline.storageImages.front().access = TextureAccess::StorageRead;
        require(!context.createComputePipeline(wrongPipeline), "Vulkan accepted access inconsistent with the SPIR-V image");
    }

    auto sample = context.createShader("tests/storage-image-fragment-sample");
    require(sample && sample->compileAndReplace(R"glsl(#version 330 core
layout(location = 0) in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); }
)glsl", R"glsl(#version 330 core
uniform sampler2D sourceImage;
uniform int sourceLevel;
layout(location = 0) out vec4 color;
void main() { color = texelFetch(sourceImage, ivec2(gl_FragCoord.xy), sourceLevel); }
)glsl"), "fullscreen sample program is unavailable");
    constexpr float vertices[] = {-1.f, -1.f, 3.f, -1.f, -1.f, 3.f};
    GeometryDesc geometryDesc;
    geometryDesc.layout = {2 * sizeof(float), {{0, 2, 0}}};
    geometryDesc.vertexCount = 3;
    const auto triangle = context.createGeometry(geometryDesc, vertices);
    RenderTargetDesc targetDesc;
    targetDesc.debugName = "tests/storage-image-color";
    targetDesc.width = 17;
    targetDesc.height = 13;
    targetDesc.colors.emplace_back();
    RenderTarget target(context, targetDesc);
    require(triangle && target.isValid(), "storage image sampling fixture unavailable");

    TextureDesc imageDesc;
    imageDesc.debugName = "tests/storage-image";
    imageDesc.width = 17;
    imageDesc.height = 13;
    imageDesc.usage = TextureUsage::Storage | TextureUsage::Sampled;
    imageDesc.format = TextureFormat::RGBA8_SRGB;
    require(!context.supportsStorageImageFormat(imageDesc.format) && !context.createTexture(imageDesc), "sRGB storage image was accepted");
    imageDesc.format = TextureFormat::RGBA8_UNorm;
    const auto wrongFormat = context.createTexture(imageDesc);
    require(wrongFormat != nullptr, "alternate supported image format is unavailable");
    imageDesc.format = TextureFormat::RGBA32_Float;

    const auto draw = [&](std::uint32_t level) {
        auto image = context.createTexture(imageDesc);
        require(image != nullptr, "storage image allocation failed");
        const auto width = mipExtent(imageDesc.width, level);
        const auto height = mipExtent(imageDesc.height, level);
        const TextureSubresource view{level, 0};
        const TextureSubresourceRange range{level, 1, 0, 1};
        const auto groups = [](std::uint32_t width, std::uint32_t height) {
            return std::array<std::uint32_t, 3>{(width + 7) / 8, (height + 7) / 8, 1};
        };
        RenderGraph graph;
        const auto source = graph.importTexture("generated image", *image);
        const auto color = graph.importTexture("sample target", *target.colorTexture());
        const auto output = graph.exportTexture("storage image sample", {color});
        graph.addPass("generate storage mips", {{source, TextureAccess::StorageWrite}},
            [&](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
                for (std::uint32_t mip = 0; mip < textureMipCount(imageDesc); ++mip) {
                    const TextureSubresource outputView{mip, 0};
                    const auto* texture = inputs.storageImage(source, outputView);
                    if (!rhi->dispatch(*generate, {}, groups(mipExtent(imageDesc.width, mip), mipExtent(imageDesc.height, mip)),
                        {{2, texture, outputView}})) return RenderGraphPassResult::Failed;
                }
                return RenderGraphPassResult::Success;
            });
        graph.addPass("rewrite storage mip", {{source, TextureAccess::StorageReadWrite, range}},
            [&](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
                if (level && inputs.storageImage(source, {0, 0})) return RenderGraphPassResult::Failed;
                return rhi->dispatch(*rewrite, {}, groups(width, height), {{2, inputs.storageImage(source, view), view}})
                    ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
            });
        graph.addPass("sample storage output", {{source, TextureAccess::ShaderSample},
            RenderGraphResourceAccess::colorAttachment(color, target.framebuffer().colorAttachments.front())},
            [&](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
                const auto* texture = inputs.sampledTexture(source);
                if (!texture || !rhi->beginRendering(target.framebuffer())) return RenderGraphPassResult::Failed;
                GraphicsPipeline pipeline;
                pipeline.shader = sample.get();
                pipeline.rasterizationState.cullMode = CullMode::None;
                rhi->setDepthStencilState({false, false});
                rhi->bindPipeline(pipeline);
                sample->setInt("sourceImage", 0);
                sample->setInt("sourceLevel", static_cast<int>(level));
                rhi->bindTexture2D(0, texture);
                rhi->draw(*triangle, 0, 3);
                rhi->endRendering();
                return rhi->checkErrors("Fullscreen storage image sample") ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
            });
        beginFrame();
        require(!context.dispatch(*generate, {}, groups(width, height), {{2, wrongFormat.get(), {}}}) &&
            !context.dispatch(*generate, {}, groups(width, height), {{2, image.get(), {textureMipCount(imageDesc), 0}}}),
            "storage image accepted the wrong format or mip");
        require(graph.executeForOutputs(&context) && graph.exportedTexture(output) == target.colorTexture() &&
            graph.stats().skippedPassCount == 0 && graph.stats().failedPassCount == 0, "storage image graph did not publish a color output");
        graph.clear();
        image.reset(); // 录制期销毁来源，已提交的绘制仍须能取到图像内容。
        submitFrame();
        const auto expected = [](int x, int y) { return glm::vec4(x / 32.f + .125f, y / 32.f, .5f, 1.f); };
        const int lastX = static_cast<int>(width) - 1;
        const int lastY = static_cast<int>(height) - 1;
        const auto corner = readPixel(*target.colorTexture(), lastX, lastY);
        for (const auto& p : {std::array<int, 2>{0, 0}, {lastX, 0}, {0, lastY}, {lastX / 2, lastY / 2}}) {
            require(glm::length(readPixel(*target.colorTexture(), p[0], p[1]) - expected(p[0], p[1])) < .00001f,
                "a fragment sample did not match the rewritten storage image");
        }
        require(glm::length(corner - expected(lastX, lastY)) < .00001f, "partial workgroup left the last output texel undefined");
        std::cout << backend << " storage image: " << width << 'x' << height << ", mip=" << level
            << ", last rgba=" << corner.r << '/' << corner.g << '/' << corner.b << '/' << corner.a << '\n';
    };

    draw(0);
    imageDesc.width = 22;
    imageDesc.height = 14;
    imageDesc.mipLevels = 2;
    require(target.resize(11, 7), "could not resize the storage image sample target");
    draw(1);
}

} // 命名空间 compute_test 结束
