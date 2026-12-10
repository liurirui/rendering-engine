#include "SceneVelocityPass.h"

#include <Assets/Material.h>
#include <Assets/MeshResource.h>
#include <Base/Logger.h>
#include <RHI/Shader.h>
#include <Renderer/MaterialSystem.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <Renderer/RenderQueue.h>
#include <exception>

NAMESPACE_START

template<typename Command>
static bool runVelocityCommand(const char* operation, Command&& command) {
    try {
        command();
        return true;
    } catch (const std::exception& error) {
        Logger::Error(std::string(operation) + ": " + error.what());
    } catch (...) {
        Logger::Error(std::string(operation) + ": unknown exception");
    }
    return false;
}

static void drawRigidSurfaces(RenderContext& context, const RenderQueue& queue, const std::vector<std::shared_ptr<Shader>>& programs,
    const CameraView& rasterView, const CameraView& stableView, const std::optional<CameraView>& previousView) {
    context.setDepthStencilState(DepthStencilState{});
    const auto currentClipFromWorld = stableView.viewProjection();
    const auto previousClipFromWorld = previousView ? previousView->viewProjection() : glm::mat4(1);
    GraphicsPipeline pipeline;
    for (std::size_t i = 0; i < queue.opaqueItems.size(); ++i) {
        const auto& item = queue.opaqueItems[i];
        auto& shader = *programs[i];
        pipeline.shader = &shader;
        pipeline.rasterizationState.cullMode = item.material->doubleSided ? CullMode::None : CullMode::Back;
        pipeline.rasterizationState.frontFaceDir = glm::determinant(glm::mat3(item.worldMatrix)) < 0.f
            ? FrontFaceDir::CW : FrontFaceDir::CCW;
        context.bindPipeline(pipeline);
        shader.setMat4("view", rasterView.view);
        shader.setMat4("projection", rasterView.projection);
        shader.setMat4("stableClipFromWorld", currentClipFromWorld);
        MaterialSystem::bindResolvedMaterial(context, item.materialAsset.get(), item.materialInstance.get(), shader);
        shader.setMat4("model", item.worldMatrix);
        const bool hasPreviousPose = previousView && item.previousWorldMatrix;
        shader.setBool("hasPreviousPose", hasPreviousPose);
        if (hasPreviousPose) shader.setMat4("previousClipFromLocal", previousClipFromWorld * *item.previousWorldMatrix);
        context.drawIndexed(*item.meshResource->geometry(), 0, static_cast<std::uint32_t>(item.meshResource->indexCount()));
    }
}

SceneVelocityExports addSceneVelocityPass(RenderGraph& graph, ShaderLibrary& shaders, std::shared_ptr<const RenderQueue> queue,
    glm::ivec2 extent, const CameraView& rasterView, const CameraView& stableView, const std::optional<CameraView>& previousView) {
    std::vector<std::shared_ptr<Shader>> programs;
    programs.reserve(queue->opaqueItems.size());
    for (const auto& item : queue->opaqueItems) {
        const auto handle = MaterialSystem::resolveShaderHandle(item.materialAsset.get(), item.materialInstance.get(), item.supportsNormalMapping);
        auto program = shaders.getRigidVelocityVariant(handle);
        if (!program) return {};
        programs.push_back(std::move(program));
    }

    RenderTargetDesc desc;
    desc.debugName = "scene/velocity";
    desc.width = extent.x;
    desc.height = extent.y;
    for (const auto format : {TextureFormat::RG16_Float, TextureFormat::RGBA8_UNorm}) {
        auto& color = desc.colors.emplace_back();
        color.format = format;
        color.sampler.minFilter = color.sampler.magFilter = TexelFilter::Nearest;
        color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    }
    desc.depth.enabled = true;
    desc.depth.storeAction = AttachmentStoreAction::Discard;
    const auto outputs = graph.createTransientFramebuffer("scene rigid velocity", desc);
    graph.addPass("scene rigid velocity", {{outputs.colors[0], TextureAccess::ColorAttachment},
        {outputs.colors[1], TextureAccess::ColorAttachment}, {outputs.depth, TextureAccess::DepthAttachment}},
        [&graph, target = outputs.framebuffer, queue, programs = std::move(programs), rasterView, stableView, previousView](RenderContext* context) {
            auto* framebuffer = graph.framebufferTarget(target);
            if (!framebuffer || !context->beginRendering(framebuffer->framebuffer())) return RenderGraphPassResult::Skipped;
            const bool drawn = runVelocityCommand("Scene velocity draw failed", [&] {
                drawRigidSurfaces(*context, *queue, programs, rasterView, stableView, previousView);
            });
            // 即使绘制失败也结束已开始的阶段。结束时的附件转换同样可能失败。
            const bool ended = runVelocityCommand("Scene velocity end failed", [&] { context->endRendering(); });
            return context->checkErrors("scene rigid velocity") && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    return {graph.exportTexture("frame scene velocity", {outputs.colors[0]}),
        graph.exportTexture("frame velocity validity", {outputs.colors[1]})};
}

NAMESPACE_END
