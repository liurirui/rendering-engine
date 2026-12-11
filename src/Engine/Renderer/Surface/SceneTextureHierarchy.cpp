#include "SceneTextureHierarchy.h"

#include <Assets/ShaderLibrary.h>
#include <Renderer/FullscreenQuad.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <RHI/Shader.h>
#include <glm/glm.hpp>
#include <stdexcept>

NAMESPACE_START

namespace {
constexpr auto pyramidFormat = TextureFormat::RGBA32_Float;

bool supportsPyramidReduction(RenderContext& context) {
    if (context.backend() == RenderBackend::OpenGL) {
        const auto device = context.deviceInfo();
        if (!device || device->apiMajor < 4 || (device->apiMajor == 4 && device->apiMinor < 3)) return false;
    }
    return context.computeCapabilities() && context.supportsStorageImageFormat(pyramidFormat);
}
}

bool SceneTextureHierarchy::prepare(RenderContext& context, std::uint32_t width, std::uint32_t height) {
    if (!quad_) quad_ = createFullscreenQuad(context);
    if (!quad_) return false;
    if (texture_ && texture_->width() == width && texture_->height() == height) return true;
    TextureDesc desc;
    desc.debugName = kind_ == Kind::ViewDepth ? "scene/hi-z" : "scene/opaque-hdr-mips";
    desc.width = width;
    desc.height = height;
    desc.format = pyramidFormat;
    desc.usage = TextureUsage::ColorAttachment | TextureUsage::Storage | TextureUsage::Sampled;
    // 两种层级都按整数坐标加载纹素，颜色过滤由反射着色器完成。
    desc.sampler.minFilter = desc.sampler.magFilter = TexelFilter::Nearest;
    desc.sampler.mipmapMode = MipmapMode::Nearest;
    desc.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    auto next = context.createTexture2D(desc);
    if (!next) return false;

    FrameBufferInfo baseFramebuffer;
    auto& color = baseFramebuffer.colorAttachments.emplace_back();
    color.texture = next.get();
    color.clearColor = glm::vec4(0.f);
    if (!context.prepareFramebuffer(baseFramebuffer)) return false;
    baseFramebuffer_.swap(baseFramebuffer);
    texture_.swap(next);
    return true;
}

RenderGraphResourceHandle SceneTextureHierarchy::addPasses(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
    RenderGraphResourceHandle source, const glm::mat4& projection) {
    const auto inputDesc = graph.textureDescription(source);
    if (!inputDesc || inputDesc->samples != 1 || !supportsPyramidReduction(context)) return {};
    const bool useDepth = kind_ == Kind::ViewDepth;
    const auto baseTechnique = useDepth ? ShaderHandle(ShaderLibrary::SceneDepthHierarchyShaderName())
        : ShaderHandle(ShaderLibrary::OpaqueColorCopyShaderName(), {"ENGINE_OPAQUE_MIP_SOURCE"});
    const auto base = shaders.getPassStrict(baseTechnique, ShaderPassType::Forward);
    const auto reduce = shaders.getComputePass(ShaderHandle(useDepth ? ShaderLibrary::SceneDepthReduceShaderName()
        : ShaderLibrary::SceneColorReduceShaderName()));
    if (!base || !reduce) return {};
    const auto group = reduce->layout().localSize;
    // 热重载可以改变 X/Y 的线程覆盖。Z 方向有多个线程时会重复写同一二维纹素，整帧旁路。
    if (!group[0] || !group[1] || group[2] != 1 || !prepare(context, inputDesc->width, inputDesc->height)) return {};

    const auto hierarchy = graph.importTexture(texture_->desc().debugName.c_str(), *texture_);
    const auto* baseName = useDepth ? "scene/hi-z-base" : "scene/opaque-mips-base";
    graph.addPass(baseName, {{source, TextureAccess::ShaderSample},
        RenderGraphResourceAccess::colorAttachment(hierarchy, baseFramebuffer_.colorAttachments.front())},
        [this, base, source, useDepth, baseName, inverseProjection = glm::inverse(projection)](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            const auto* sourceTexture = inputs.sampledTexture(source);
            if (!sourceTexture || !rhi->beginRendering(baseFramebuffer_)) return RenderGraphPassResult::Skipped;
            const bool drawn = runRenderCommand(baseName, [&] {
                rhi->setDepthStencilState({false, false});
                GraphicsPipeline pipeline;
                pipeline.shader = base.get();
                pipeline.rasterizationState.cullMode = CullMode::None;
                rhi->bindPipeline(pipeline);
                if (!rhi->bindPassTexture2D(0, *sourceTexture)) throw std::runtime_error("Texture pyramid could not bind its source.");
                base->setInt(useDepth ? "sceneDepth" : "opaqueSource", 0);
                if (useDepth) base->setMat4("inverseProjection", inverseProjection);
                rhi->draw(*quad_, 0, 6);
            });
            const bool ended = runRenderCommand(baseName, [&] { rhi->endRendering(); });
            return rhi->checkErrors(baseName) && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });

    // 每轮仅读前一级，只写本级。帧图按子资源插入屏障，全部层级写完才能发布整张层级图。
    const auto& desc = texture_->desc();
    for (std::uint32_t level = 1; level < textureMipCount(desc); ++level) {
        const auto width = mipExtent(desc.width, level);
        const auto height = mipExtent(desc.height, level);
        const std::array groups{1u + (width - 1u) / group[0], 1u + (height - 1u) / group[1], 1u};
        graph.addPass(useDepth ? "scene/hi-z-reduce" : "scene/opaque-mips-reduce", {{hierarchy, TextureAccess::StorageRead, {level - 1, 1, 0, 1}},
            {hierarchy, TextureAccess::StorageWrite, {level, 1, 0, 1}}},
            [hierarchy, level, groups, reduce](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
                const TextureSubresource source{level - 1, 0}, destination{level, 0};
                return rhi->dispatch(*reduce, {}, groups, {{0, inputs.storageImage(hierarchy, source), source},
                    {1, inputs.storageImage(hierarchy, destination), destination}})
                    ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
            });
    }
    return hierarchy;
}

NAMESPACE_END
