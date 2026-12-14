#include "AnalyticFog.h"
#include "FroxelFog.h"

#include <Assets/ShaderLibrary.h>
#include <Base/Camera.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <RHI/Shader.h>
#include <cmath>
#include <limits>
#include <stdexcept>

NAMESPACE_START

std::optional<AnalyticFog> resolveAnalyticFog(const AnalyticFogOptions& options, float eyeHeight,
    bool multisampled, bool shadowDebug, SceneFogStatus& status) {
    status = SceneFogStatus::Disabled;
    if (!options.enabled || options.extinction == 0.f) return {};

    status = SceneFogStatus::InvalidSettings;
    if (!std::isfinite(options.extinction) || options.extinction < 0.f || !std::isfinite(eyeHeight) ||
        !std::isfinite(options.referenceHeight) || !std::isfinite(options.heightFalloff) || options.heightFalloff < 0.f ||
        !std::isfinite(options.maxDistance) || options.maxDistance <= 0.f ||
        !std::isfinite(options.color.r) || options.color.r < 0.f || !std::isfinite(options.color.g) || options.color.g < 0.f ||
        !std::isfinite(options.color.b) || options.color.b < 0.f) return {};
    const double logEyeExtinction = std::log(double(options.extinction)) -
        double(options.heightFalloff) * (double(eyeHeight) - options.referenceHeight);
    constexpr auto maxFloat = (std::numeric_limits<float>::max)();
    if (std::abs(logEyeExtinction) > maxFloat || double(options.heightFalloff) * options.maxDistance > maxFloat) return {};

    if (multisampled) {
        status = SceneFogStatus::Multisampled;
        return {};
    }
    if (shadowDebug) {
        status = SceneFogStatus::ShadowDebug;
        return {};
    }
    status = SceneFogStatus::Unavailable;
    return AnalyticFog{options.color, static_cast<float>(logEyeExtinction), options.heightFalloff, options.maxDistance};
}

void addSceneFogPass(RenderGraph& graph, ShaderLibrary& shaders, const Geometry& quad, FrameBufferInfo& target,
    RenderGraphResourceHandle color, RenderGraphResourceHandle emissive, RenderGraphResourceHandle depth,
    const CameraView& view, const std::optional<AnalyticFog>& fog, const FroxelFogGrid& grid, SceneFogStatus& status, FroxelFogStats& stats) {
    constexpr auto name = "scene/fog-composite";
    const auto analytic = fog
        ? shaders.getPassStrict(ShaderHandle(ShaderLibrary::AnalyticFogShaderName()), ShaderPassType::Forward)
        : nullptr;
    if (!analytic && !grid.composite) return;

    using Access = RenderGraphResourceAccess;
    std::vector<Access> accesses{{depth, TextureAccess::ShaderSample}, Access::colorAttachment(color, target.colorAttachments[0]),
        Access::colorAttachment(emissive, target.colorAttachments[1])};
    if (grid.composite) {
        accesses.push_back(Access::sampleIfWritten(grid.integrated));
        accesses.push_back(Access::sampleIfWritten(grid.medium));
    }
    graph.addPass(name, std::move(accesses),
        [&quad, &target, &status, &stats, analytic, depth, fog, grid, inverseProjection = glm::inverse(view.projection),
            worldFromView = glm::inverse(view.view), name](RenderContext* context, const RenderGraphPassInputs& inputs) {
            const auto* sceneDepth = inputs.sampledTexture(depth);
            const auto* integrated = grid.composite ? inputs.sampledTexture(grid.integrated) : nullptr;
            const bool usedHistory = stats.temporal == FroxelTemporalStatus::Seeded || stats.temporal == FroxelTemporalStatus::Reprojected;
            const auto* medium = grid.composite ? inputs.sampledTexture(grid.medium) : nullptr;
            if (!sceneDepth || ((!integrated || !medium) && !analytic) || !context->beginRendering(target))
                return RenderGraphPassResult::Skipped;
            constexpr auto prepare = "prepare analytic fog draw";
            bool useVolume = false;
            bool hasShader = false;
            const bool configured = runRenderCommand(prepare, [&] {
                useVolume = integrated && medium && context->bindPassTexture3D(1, *integrated) &&
                    context->bindPassTexture3D(2, *medium);
                const auto& shader = useVolume ? grid.composite : analytic;
                if (!shader) return;
                hasShader = true;
                GraphicsPipeline pipeline;
                pipeline.shader = shader.get();
                pipeline.rasterizationState.cullMode = CullMode::None;
                // 颜色为 L + T * C，遮罩只衰减自发光。两个目的附件的 alpha 都保持原值。
                const BlendState blend{BlendFactor::One, BlendFactor::OneMinusSrcAlpha, BlendFactor::Zero, BlendFactor::One};
                pipeline.rasterizationState.blendState.attachmentsBlendState = {{0, blend}, {1, blend}};
                context->setDepthStencilState({false, false});
                context->bindPipeline(pipeline);
                if (!context->bindPassTexture2D(0, *sceneDepth)) throw std::runtime_error("Analytic fog could not bind scene depth.");
                shader->setInt("sceneDepth", 0);
                shader->setMat4("inverseProjection", inverseProjection);
                shader->setFloat("maxDistance", useVolume ? grid.maxDistance : fog->maxDistance);
                if (useVolume) {
                    shader->setInt("integratedFog", 1);
                    shader->setInt("fogMedium", 2);
                    shader->setBool("interpolateIntegratedFog", usedHistory);
                    shader->setFloat("nearDistance", Camera::nearPlane);
                    shader->setInt("tileSize", static_cast<int>(grid.tileSize));
                } else {
                    shader->setMat4("worldFromView", worldFromView);
                    shader->setVec3("fogColor", fog->color);
                    shader->setFloat("logEyeExtinction", fog->logEyeExtinction);
                    shader->setFloat("heightFalloff", fog->heightFalloff);
                }
            });
            // 两张颜色附件均为 Load。准备失败时检查并记录原生错误，结束阶段后仍可用之前的内容。
            const bool ready = context->checkErrors(prepare) && configured && hasShader;
            const bool drawn = ready && runRenderCommand(name, [&] { context->draw(quad, 0, 6); });
            const bool ended = runRenderCommand(name, [&] { context->endRendering(); });
            if (!context->checkErrors(name) || !ended) return RenderGraphPassResult::Failed;
            if (!drawn) return RenderGraphPassResult::Skipped;
            status = useVolume ? SceneFogStatus::Froxel : SceneFogStatus::Analytic;
            if (useVolume) {
                stats.extent = grid.extent;
                stats.tileSize = grid.tileSize;
                stats.imageBytes = grid.imageBytes;
                stats.fallback = FroxelFogFallback::None;
                stats.localMediaCount = grid.localMediaCount;
                stats.localTileReferences = grid.localTileReferences;
            }
            return RenderGraphPassResult::Success;
        });
}

NAMESPACE_END
