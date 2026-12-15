#include "SceneVelocityPass.h"
#include "SceneNormalRoughnessPass.h"
#include "ScreenSpaceReflection.h"

#include <Assets/Material.h>
#include <Assets/MeshResource.h>
#include <Renderer/IBLSystem.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RigidInstancing.h>
#include <RHI/Shader.h>
#include <Renderer/MaterialSystem.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <Renderer/RenderQueue.h>

NAMESPACE_START

struct VelocityMatrices {
    glm::mat4 current;
    std::optional<glm::mat4> previous;
};

struct ReflectionEnvironment {
    const IBLSystem* ibl;
};

static void drawSurfaces(RenderContext& context, const RenderQueue& queue, const std::vector<std::shared_ptr<Shader>>& programs,
    const CameraView& rasterView, const std::optional<VelocityMatrices>& motion, float materialMipBias,
    const std::optional<ReflectionEnvironment>& reflections) {
    context.setDepthStencilState(DepthStencilState{});
    GraphicsPipeline pipeline;
    MaterialSystem::PassBindings materialBindings(materialMipBias);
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
        if (reflections) {
            shader.setVec3("viewPos", rasterView.position);
            IBLSystem::bindToShader(context, shader, reflections->ibl);
        }
        materialBindings.bind(context, item.material, shader);
        shader.setBool("hasNormalMap", item.material->hasNormalMap() && item.supportsNormalMapping);
        shader.setMat4("model", item.worldMatrix);
        if (motion) {
            shader.setMat4("stableClipFromWorld", motion->current);
            const bool hasPreviousPose = motion->previous && item.previousWorldMatrix;
            shader.setBool("hasPreviousPose", hasPreviousPose);
            if (hasPreviousPose) shader.setMat4("previousClipFromLocal", *motion->previous * *item.previousWorldMatrix);
        }
        i += drawRenderRun(context, shader, queue.opaqueItems, i, queue.enableInstancing,
            queue.executionStats ? &queue.executionStats->surfaceInstancing : nullptr,
            motion && motion->previous ? &*motion->previous : nullptr) - 1;
    }
}

static RenderGraphFramebufferViews addSurfacePass(RenderGraph& graph, ShaderLibrary& shaders, std::shared_ptr<const RenderQueue> queue,
    glm::ivec2 extent, const CameraView& rasterView, const std::optional<VelocityMatrices>& motion, float materialMipBias,
    bool retainDepth, const std::optional<ReflectionEnvironment>& reflections, bool* allStorePreviousDepth = nullptr) {
    const auto variant = motion ? SurfaceShaderVariant::RigidVelocity :
        reflections ? SurfaceShaderVariant::ReflectionTerms : SurfaceShaderVariant::NormalRoughness;
    std::vector<std::shared_ptr<Shader>> programs;
    programs.reserve(queue->opaqueItems.size());
    // 队列按着色器和宏分组。只在本次建图中复用相邻项的解析结果，热重载后下一帧重新验证。
    const ShaderHandle* previous = nullptr;
    for (const auto& item : queue->opaqueItems) {
        if (previous && previous->name == item.shader.name && previous->defines == item.shader.defines) {
            programs.push_back(programs.back());
            continue;
        }
        bool storesPreviousDepth = false;
        auto program = shaders.getSurfaceVariant(item.shader, variant, &storesPreviousDepth);
        if (!program) return {};
        if (allStorePreviousDepth && !storesPreviousDepth) *allStorePreviousDepth = false;
        programs.push_back(std::move(program));
        previous = &item.shader;
    }

    RenderTargetDesc desc;
    desc.debugName = motion ? "scene/velocity" : reflections ? "scene/ssr-terms" : "scene/normal-roughness";
    desc.width = extent.x;
    desc.height = extent.y;
    if (reflections) {
        desc.colors.emplace_back().format = TextureFormat::RGBA32_Float;
        desc.colors.emplace_back().format = TextureFormat::RGBA32_Float;
    } else {
        if (motion) desc.colors.emplace_back().format = TextureFormat::RG16_Float;
        desc.colors.emplace_back().format = TextureFormat::RGBA8_UNorm;
    }
    for (auto& color : desc.colors) {
        color.sampler.minFilter = color.sampler.magFilter = TexelFilter::Nearest;
        color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    }
    desc.depth.enabled = true;
    desc.depth.storeAction = retainDepth ? AttachmentStoreAction::Store : AttachmentStoreAction::Discard;
    desc.depth.sampler.minFilter = desc.depth.sampler.magFilter = TexelFilter::Nearest;
    desc.depth.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    const char* label = motion ? "scene rigid velocity" : reflections ? "scene SSR material terms" : "scene normal roughness";
    const auto outputs = graph.createTransientFramebuffer(label, desc);
    std::vector<RenderGraphResourceAccess> accesses;
    for (const auto color : outputs.colors) accesses.emplace_back(color, TextureAccess::ColorAttachment);
    accesses.emplace_back(outputs.depth, TextureAccess::DepthAttachment);
    graph.addPass(label, std::move(accesses),
        [&graph, target = outputs.framebuffer, queue, programs = std::move(programs), rasterView, motion, materialMipBias,
            reflections, label](RenderContext* context) {
            auto* framebuffer = graph.framebufferTarget(target);
            if (!framebuffer || !context->beginRendering(framebuffer->framebuffer())) return RenderGraphPassResult::Skipped;
            const bool drawn = runRenderCommand(label, [&] {
                drawSurfaces(*context, *queue, programs, rasterView, motion, materialMipBias, reflections);
            });
            // 即使绘制失败也结束已开始的阶段。结束时的附件转换同样可能失败。
            const bool ended = runRenderCommand(label, [&] { context->endRendering(); });
            return context->checkErrors(label) && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    return outputs;
}

SceneVelocityOutputs addSceneVelocityPass(RenderGraph& graph, ShaderLibrary& shaders, std::shared_ptr<const RenderQueue> queue,
    glm::ivec2 extent, const CameraView& rasterView, const CameraView& stableView, const std::optional<CameraView>& previousView,
    bool requestPreviousDepth, float materialMipBias) {
    VelocityMatrices motion{stableView.viewProjection()};
    if (previousView) motion.previous = previousView->viewProjection();
    bool hasPreviousDepth = requestPreviousDepth;
    const auto outputs = addSurfacePass(graph, shaders, std::move(queue), extent, rasterView, motion, materialMipBias, false,
        std::nullopt, &hasPreviousDepth);
    if (outputs.colors.empty()) return {};
    return {outputs.colors[0], outputs.colors[1], hasPreviousDepth};
}

SceneNormalRoughnessOutput addSceneNormalRoughnessPass(RenderGraph& graph, ShaderLibrary& shaders,
    std::shared_ptr<const RenderQueue> queue, glm::ivec2 extent, const CameraView& rasterView, float materialMipBias,
    bool retainDepth) {
    const auto outputs = addSurfacePass(graph, shaders, std::move(queue), extent, rasterView, std::nullopt, materialMipBias, retainDepth,
        std::nullopt);
    if (outputs.colors.empty()) return {};
    return {outputs.colors.front(), retainDepth ? outputs.depth : RenderGraphResourceHandle{}};
}

SceneReflectionTerms addSceneReflectionTermsPass(RenderGraph& graph, ShaderLibrary& shaders,
    std::shared_ptr<const RenderQueue> queue, glm::ivec2 extent, const CameraView& rasterView, float materialMipBias,
    const IBLSystem* ibl) {
    const auto outputs = addSurfacePass(graph, shaders, std::move(queue), extent, rasterView, std::nullopt, materialMipBias, false,
        ReflectionEnvironment{ibl});
    if (outputs.colors.empty()) return {};
    return {outputs.colors[0], outputs.colors[1]};
}

NAMESPACE_END
