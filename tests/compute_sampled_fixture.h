#pragma once

#include "compute_buffer_fixture.h"
#include <Engine/Renderer/FullscreenQuad.h>

namespace compute_test {

template<class BeginFrame, class SubmitFrame, class DispatchWithHostState>
void verifyComputeSampledTextures(RenderContext& context, const char* backend, BeginFrame beginFrame, SubmitFrame submitFrame,
    DispatchWithHostState dispatchWithHostState) {
    RenderTargetDesc targetDesc;
    targetDesc.width = 4;
    targetDesc.height = 3;
    targetDesc.debugName = "tests/compute sampled color and depth";
    auto& colorDesc = targetDesc.colors.emplace_back();
    colorDesc.format = TextureFormat::RGBA16_Float;
    colorDesc.sampler.minFilter = TexelFilter::Nearest;
    colorDesc.sampler.magFilter = TexelFilter::Linear;
    targetDesc.depth.enabled = true;
    targetDesc.depth.format = TextureFormat::D24_UNorm;
    targetDesc.depth.useStencil = false;
    targetDesc.depth.sampler.minFilter = targetDesc.depth.sampler.magFilter = TexelFilter::Nearest;
    RenderTarget target(context, targetDesc);
    const auto quad = createFullscreenQuad(context);
    const auto raster = context.createShader("tests/raster inputs for compute");
    constexpr auto vertex = R"glsl(#version 420 core
layout(location = 0) in vec3 position;
void main() { gl_Position = vec4(position.xy, 0.0, 1.0); }
)glsl";
    constexpr auto fragment = R"glsl(#version 420 core
layout(location = 0) out vec4 color;
void main() {
    bool left = gl_FragCoord.x < 2.0;
    color = vec4(left ? .125 : .625, 0.0, 0.0, 1.0);
    gl_FragDepth = left ? .25 : .75;
}
)glsl";
    require(target.isValid() && quad && raster && raster->compileAndReplace(vertex, fragment),
        "could not set up raster inputs for compute sampling");

    const ComputePipelineDesc desc{"tests/compute-sample", R"glsl(#version 430 core
layout(local_size_x = 1, local_size_y = 1) in;
layout(std430, binding = 0) writeonly buffer Result { vec4 data[]; } result;
layout(rgba32f, binding = 2) writeonly uniform image2D outputImage;
layout(binding = 3) uniform sampler2D depthInput;
layout(binding = 4) uniform sampler2D colorInput;
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    float minified = float(textureLod(colorInput, vec2(.5625, .5), 1.0).r);
    float magnified = float(textureLod(colorInput, vec2(.5625, .5), -1.0).r);
    vec4 value = vec4(float(texelFetch(colorInput, p, 0).r), texelFetch(depthInput, p, 0).r, minified, magnified);
    result.data[p.y * imageSize(outputImage).x + p.x] = value;
    imageStore(outputImage, p, value);
}
)glsl", {{0, BufferAccess::StorageWrite}}, {{2, TextureFormat::RGBA32_Float, TextureAccess::StorageWrite}}, {3, 4}};
    const auto pipeline = context.createComputePipeline(desc);
    require(pipeline && pipeline->layout().sampledTextureSlots.size() == 2, "could not reflect two sampled Compute inputs");
    auto wrongSlot = desc;
    wrongSlot.sampledTextureSlots.back() = 5;
    auto wrongSampler = desc;
    const auto samplerDeclaration = wrongSampler.source.find("sampler2D colorInput;");
    require(samplerDeclaration != std::string::npos, "could not locate sampler declaration in test");
    wrongSampler.source.insert(samplerDeclaration, "u");
    require(!context.createComputePipeline(wrongSlot) && !context.createComputePipeline(wrongSampler),
        "compute reflection accepted the wrong binding or integer sampler");

    TextureDesc outputDesc;
    outputDesc.width = targetDesc.width;
    outputDesc.height = targetDesc.height;
    outputDesc.format = TextureFormat::RGBA32_Float;
    outputDesc.usage = TextureUsage::Storage | TextureUsage::Sampled;
    const auto image = context.createTexture(outputDesc);
    std::array<glm::vec4, 12> values{};
    const BufferRange range{0, sizeof(values)};
    const auto output = context.createBuffer({range.byteSize, BufferUsage::Storage, BufferHostAccess::Readback, "tests/compute-samples"});
    require(image && output, "compute sampling output resources could not be allocated");
    const std::array<std::uint32_t, 3> groups{outputDesc.width, outputDesc.height, 1};

    RenderGraph graph;
    auto& framebuffer = target.framebuffer();
    const auto color = graph.importTexture("sampled color", *target.colorTexture());
    const auto depth = graph.importTexture("sampled depth", *target.depthTexture());
    const auto storage = graph.importTexture("compute image output", *image);
    const auto result = graph.importBuffer("compute sample values", *output, range, BufferAccess::Undefined);
    graph.addPass("raster color and depth", {RenderGraphResourceAccess::colorAttachment(color, framebuffer.colorAttachments.front()),
        RenderGraphResourceAccess::depthAttachment(depth, framebuffer.depthStencilAttachment, DepthAttachmentUse::Write)},
        [&](RenderContext* rhi, const RenderGraphPassInputs&) {
            if (!rhi->beginRendering(framebuffer)) return RenderGraphPassResult::Failed;
            GraphicsPipeline draw;
            draw.shader = raster.get();
            draw.rasterizationState.cullMode = CullMode::None;
            rhi->setDepthStencilState({true, true});
            rhi->bindPipeline(draw);
            rhi->draw(*quad, 0, 6);
            rhi->endRendering();
            return rhi->checkErrors("Raster inputs for compute") ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    graph.addPass("compute reads color and depth", {{depth, TextureAccess::ShaderSample}, {color, TextureAccess::ShaderSample},
        {storage, TextureAccess::StorageWrite, {0, 1, 0, 1}}, {result, BufferAccess::StorageWrite, range}},
        [&](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            const std::vector<ComputeBufferBinding> buffers{{0, inputs.buffer(result, range), range}};
            const std::vector<ComputeImageBinding> images{{2, inputs.storageImage(storage), {}}};
            const auto* depthInput = inputs.sampledTexture(depth);
            const auto* colorInput = inputs.sampledTexture(color);
            require(depthInput && colorInput && images.front().texture && buffers.front().buffer,
                "graph did not expose the resources for compute sampling");
            require(!rhi->dispatch(*pipeline, buffers, groups, images, {{3, depthInput}}) &&
                !rhi->dispatch(*pipeline, buffers, groups, images, {{3, depthInput}, {3, colorInput}}) &&
                !rhi->dispatch(*pipeline, buffers, groups, images, {{3, depthInput}, {4, images.front().texture}}),
                "invalid sampled bindings or sampled/storage alias were accepted");
            return dispatchWithHostState([&] { return rhi->dispatch(*pipeline, buffers, groups, images, {{4, colorInput}, {3, depthInput}}); })
                ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    graph.addPass("read compute samples", {{result, BufferAccess::HostRead, range}},
        [](RenderContext*, const RenderGraphPassInputs&) { return RenderGraphPassResult::Success; });

    beginFrame();
    if (context.backend() == RenderBackend::Vulkan) {
        require(context.transitionTexture(*image, TextureAccess::StorageWrite, {}), "could not prepare the Vulkan storage output");
        require(!context.dispatch(*pipeline, {{0, output.get(), range}}, groups, {{2, image.get(), {}}},
            {{3, target.depthTexture()}, {4, target.colorTexture()}}), "Vulkan accepted sampling before the layout transition");
    }
    require(graph.execute(&context) && !graph.stats().failedPassCount && !graph.stats().skippedPassCount,
        "raster to compute sampling graph did not complete");
    submitFrame();
    require(context.readBuffer(*output, range, values.data()), "could not read compute texture samples");
    std::cout << backend << " sampled raster color/depth: " << values.size() << " pixels, depth=" << values.front().g
        << '/' << values.back().g << ", minification/magnification=" << values.front().b << '/' << values.front().a << '\n';
    for (std::size_t i = 0; i < values.size(); ++i) {
        // 缩小取右侧最近邻 .625，放大按 .75 权重向右插值为 .5。两者都只读取基础级。
        const bool left = (i % outputDesc.width) < 2;
        const glm::vec4 expected(left ? .125f : .625f, left ? .25f : .75f, .625f, .5f);
        require(glm::length(values[i] - expected) < 1e-6f, "compute sampling did not reproduce raster color or depth");
    }
}

} // 命名空间 compute_test 结束
