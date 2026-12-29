#include "SceneVelocityPass.h"
#include "SceneNormalRoughnessPass.h"
#include "ScreenSpaceReflection.h"

#include <algorithm>
#include <Assets/Material.h>
#include <Assets/MeshResource.h>
#include <Renderer/IBLSystem.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RigidInstancing.h>
#include <RHI/Shader.h>
#include <Renderer/MaterialSystem.h>
#include <Renderer/MeshPassPipeline.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <Renderer/RenderQueue.h>

NAMESPACE_START

struct VelocityMatrices {
    glm::mat4 current;
    std::optional<glm::mat4> previous;
    bool includeNormals = false;
};

struct ReflectionEnvironment {
    const IBLSystem* ibl;
    bool includeNormals;
};

struct SurfaceProgram {
    std::shared_ptr<Shader> shader;
    std::uint64_t standardVelocityRevision = 0;

    bool isStandardVelocity() const {
        return standardVelocityRevision && shader->programRevision() == standardVelocityRevision;
    }
};

static void drawSurfaces(RenderContext& context, const RenderQueue& queue, const std::vector<SurfaceProgram>& programs,
    const CameraView& rasterView, const std::optional<VelocityMatrices>& motion, float materialMipBias,
    const std::optional<ReflectionEnvironment>& reflections, const Precipitation& precipitation,
    const RenderGraphPassInputs& inputs) {
    // 首帧和切镜没有前视图。已核验的内置程序只会写零，附件的清屏值已满足契约。
    // 只能整轮省略。单件无历史的前景仍可能遮挡后方有速度的物体，自定义程序也必须照常执行。
    if (motion && !motion->previous && std::all_of(programs.begin(), programs.end(),
        [](const SurfaceProgram& program) { return program.isStandardVelocity(); })) return;

    context.setDepthStencilState(DepthStencilState{});
    RenderContext::MeshDrawScope draws(context);
    MeshPassPipeline pipeline(MeshPassPipeline::Output::Surface);
    MaterialSystem::PassBindings materialBindings(materialMipBias);
    bool samplingDisabled = false;
    const auto items = queue.opaqueItems();
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        const auto& program = programs[i];
        auto& shader = *program.shader;
        const bool programChanged = pipeline.bind(context, shader, item);
        if (programChanged) {
            shader.setMat4("view", rasterView.view);
            shader.setMat4("projection", rasterView.projection);
            if (motion) shader.setMat4("stableClipFromWorld", motion->current);
            if (!motion || motion->includeNormals) precipitation.bind(context, shader, inputs);
            if (reflections) {
                shader.setVec3("viewPos", rasterView.position);
                IBLSystem::bindToShader(context, shader, reflections->ibl);
            }
        }
        const bool opaqueVelocity = program.isStandardVelocity() && item.material->alphaMode != MaterialAlphaMode::Mask;
        if (opaqueVelocity) {
            // 速度着色器只在遮罩丢弃时需要材质。显式关闭采样，避免沿用上一项的遮罩和贴图。
            if (!samplingDisabled || programChanged) {
                shader.setInt("alphaMode", 0);
                shader.setBool("hasDiffuseMap", false);
                shader.setInt("diffuseMap", 2);
                context.bindTexture2D(2, nullptr);
            }
        } else {
            // 恢复完整路径时，哪怕再次遇到同一遮罩快照也要重写被覆盖的状态。
            if (samplingDisabled) materialBindings = MaterialSystem::PassBindings(materialMipBias);
            materialBindings.bind(context, item.material, shader);
            shader.setBool("hasNormalMap", item.material->hasNormalMap() && item.supportsNormalMapping);
        }
        samplingDisabled = opaqueVelocity;
        shader.setMat4("model", item.worldMatrix);
        if (motion) {
            const bool hasPreviousPose = motion->previous && item.previousWorldMatrix;
            shader.setBool("hasPreviousPose", hasPreviousPose);
            if (hasPreviousPose) shader.setMat4("previousClipFromLocal", *motion->previous * *item.previousWorldMatrix);
        }
        i += drawRenderRun(context, shader, items, i, queue.enableInstancing,
            queue.executionStats ? &queue.executionStats->surfaceInstancing : nullptr,
            motion && motion->previous ? &*motion->previous : nullptr, nullptr,
            opaqueVelocity ? RigidBatchPolicy::OpaqueVelocity : RigidBatchPolicy::Material) - 1;
    }
}

static RenderGraphFramebufferViews addSurfacePass(RenderGraph& graph, ShaderLibrary& shaders, std::shared_ptr<const RenderQueue> queue,
    glm::ivec2 extent, const CameraView& rasterView, const std::optional<VelocityMatrices>& motion, float materialMipBias,
    bool retainDepth, const std::optional<ReflectionEnvironment>& reflections, const Precipitation& precipitation,
    bool* allStorePreviousDepth = nullptr) {
    auto variant = SurfaceShaderVariant::NormalRoughness;
    const bool combinedMotion = motion && motion->includeNormals;
    if (motion) variant = combinedMotion ? SurfaceShaderVariant::VelocityWithNormals : SurfaceShaderVariant::RigidVelocity;
    if (reflections) variant = reflections->includeNormals ?
        SurfaceShaderVariant::ReflectionWithNormals : SurfaceShaderVariant::ReflectionTerms;
    std::vector<SurfaceProgram> programs;
    programs.reserve(queue->opaqueOrder.size());
    // 队列按着色器和宏分组。只在本次建图中复用相邻项的解析结果，热重载后下一帧重新验证。
    const RenderItem* previous = nullptr;
    for (const auto index : queue->opaqueOrder) {
        const auto& item = queue->items[index];
        if (previous && previous->sameShader(item)) {
            programs.push_back(programs.back());
            continue;
        }
        bool storesPreviousDepth = false;
        std::uint64_t revision = 0;
        auto program = shaders.getSurfaceVariant(item.shader(), variant, &storesPreviousDepth, &revision);
        if (!program) return {};
        if (allStorePreviousDepth && !storesPreviousDepth) *allStorePreviousDepth = false;
        programs.push_back({std::move(program), revision});
        previous = &item;
    }

    RenderTargetDesc desc;
    desc.debugName = combinedMotion ? "scene/velocity-normals" :
        motion ? "scene/velocity" : reflections ? "scene/ssr-terms" : "scene/normal-roughness";
    desc.width = extent.x;
    desc.height = extent.y;
    if (reflections) {
        desc.colors.emplace_back().format = TextureFormat::RGBA32_Float;
        desc.colors.emplace_back().format = TextureFormat::RGBA32_Float;
        if (reflections->includeNormals) desc.colors.emplace_back().format = TextureFormat::RGBA8_UNorm;
    } else {
        if (motion) desc.colors.emplace_back().format = TextureFormat::RG16_Float;
        desc.colors.emplace_back().format = TextureFormat::RGBA8_UNorm;
        if (combinedMotion) desc.colors.emplace_back().format = TextureFormat::RGBA8_UNorm;
    }
    for (auto& color : desc.colors) {
        color.sampler.minFilter = color.sampler.magFilter = TexelFilter::Nearest;
        color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    }
    desc.depth.enabled = true;
    desc.depth.storeAction = retainDepth ? AttachmentStoreAction::Store : AttachmentStoreAction::Discard;
    desc.depth.sampler.minFilter = desc.depth.sampler.magFilter = TexelFilter::Nearest;
    desc.depth.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    const char* label = combinedMotion ? "scene velocity and normal roughness" :
        motion ? "scene rigid velocity" : reflections ? "scene SSR material terms" : "scene normal roughness";
    const auto outputs = graph.createTransientFramebuffer(label, desc);
    std::vector<RenderGraphResourceAccess> accesses;
    for (const auto color : outputs.colors) accesses.emplace_back(color, TextureAccess::ColorAttachment);
    accesses.emplace_back(outputs.depth, TextureAccess::DepthAttachment);
    precipitation.declareRead(accesses);
    graph.addPass(label, std::move(accesses),
        [&graph, target = outputs.framebuffer, queue, programs = std::move(programs), rasterView, motion, materialMipBias,
            reflections, precipitation, label](RenderContext* context, const RenderGraphPassInputs& inputs) {
            auto* framebuffer = graph.framebufferTarget(target);
            if (!framebuffer || !context->beginRendering(framebuffer->framebuffer())) return RenderGraphPassResult::Skipped;
            const bool drawn = runRenderCommand(label, [&] {
                drawSurfaces(*context, *queue, programs, rasterView, motion, materialMipBias, reflections, precipitation, inputs);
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
        std::nullopt, {}, &hasPreviousDepth);
    if (outputs.colors.empty()) return {};
    return {outputs.colors[0], outputs.colors[1], hasPreviousDepth};
}

SceneNormalRoughnessOutput addSceneNormalRoughnessPass(RenderGraph& graph, ShaderLibrary& shaders,
    std::shared_ptr<const RenderQueue> queue, glm::ivec2 extent, const CameraView& rasterView, float materialMipBias,
    bool retainDepth, const Precipitation& precipitation, const CameraView* stableView, const CameraView* previousStableView) {
    // 只有全部可见图元都能写出相同约定的三个附件时合并。首帧、切镜或变体缺失仍走独立阶段。
    if (stableView && previousStableView && !queue->opaqueOrder.empty()) {
        const VelocityMatrices motion{stableView->viewProjection(), previousStableView->viewProjection(), true};
        const auto shared = addSurfacePass(graph, shaders, queue, extent, rasterView, motion, materialMipBias,
            retainDepth, std::nullopt, precipitation);
        if (shared.colors.size() == 3) {
            return {shared.colors[2], retainDepth ? shared.depth : RenderGraphResourceHandle{},
                {shared.colors[0], shared.colors[1], true}};
        }
    }
    const auto outputs = addSurfacePass(graph, shaders, std::move(queue), extent, rasterView, std::nullopt, materialMipBias, retainDepth,
        std::nullopt, precipitation);
    if (outputs.colors.empty()) return {};
    return {outputs.colors.front(), retainDepth ? outputs.depth : RenderGraphResourceHandle{}};
}

SceneReflectionTerms addSceneReflectionTermsPass(RenderGraph& graph, ShaderLibrary& shaders,
    std::shared_ptr<const RenderQueue> queue, glm::ivec2 extent, const CameraView& rasterView, float materialMipBias,
    const IBLSystem* ibl, const Precipitation& precipitation, bool includeNormals) {
    const auto outputs = addSurfacePass(graph, shaders, std::move(queue), extent, rasterView, std::nullopt, materialMipBias, false,
        ReflectionEnvironment{ibl, includeNormals}, precipitation);
    if (outputs.colors.empty()) return {};
    return {outputs.colors[0], outputs.colors[1], includeNormals ? outputs.colors[2] : RenderGraphResourceHandle{}};
}

NAMESPACE_END
