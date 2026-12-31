#include "Renderer.h"
#include "Volume/VolumeProfile.h"

#include "Display/DisplayRenderer.h"
#include "Display/ViewExposure.h"
#include "Lighting/ClusteredLights.h"
#include "MeshRenderer.h"
#include "PostProcessRenderer.h"
#include "Surface/SceneVelocityPass.h"
#include "Surface/ScreenSpaceReflection.h"
#include "RenderGraph/RenderGraph.h"
#include "RenderGraph/GraphProfiler.h"
#include "Volume/FroxelTemporalHistory.h"
#include <Assets/AssetManager.h>
#include <Assets/AssetTypes.h>
#include <Base/Logger.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <set>

NAMESPACE_START

class Renderer::FroxelProfile {
public:
    FroxelProfile(RenderContext& context, RenderViewId viewId) : viewId_(viewId) {
        for (auto& timer : timers_) timer = context.createPassGpuTimer();
        schedule_.reserve(stages_.size());
    }

    RenderViewId viewId() const { return viewId_; }

    const std::vector<RenderGraph::PassGpuTiming>& beginFrame(const MeshRenderer& meshRenderer) {
        ++frame_;
        schedule_.clear();
        for (std::size_t stage = 0; stage < timers_.size(); ++stage) {
            if (!timers_[stage]) continue;
            while (const auto sample = timers_[stage]->poll()) completed_[stage] = sample;
        }
        for (const auto& [name, stage] : stages_) {
            const auto& timer = timers_[static_cast<std::size_t>(stage)];
            if (!timer) continue;
            RenderGraph::PassGpuTiming timing{name, timer.get(), frame_};
            if (stage == FroxelGpuStage::Composite) {
                timing.keepSample = [&meshRenderer] { return meshRenderer.sceneFogStatus() == SceneFogStatus::Froxel; };
            }
            schedule_.push_back(std::move(timing));
        }
        return schedule_;
    }

    FroxelGpuStats stats() const {
        FroxelGpuStats stats;
        stats.available = !schedule_.empty();
        for (std::size_t stage = 0; stage < completed_.size(); ++stage) {
            if (const auto& sample = completed_[stage])
                stats.stages[stage] = FroxelGpuSample{sample->milliseconds, frame_ - sample->tag};
        }
        return stats;
    }

private:
    static constexpr auto count = static_cast<std::size_t>(FroxelGpuStage::Count);
    static constexpr std::array stages_{
        std::pair{std::string_view("inject fog media"), FroxelGpuStage::Injection},
        std::pair{std::string_view("seed fog history"), FroxelGpuStage::History},
        std::pair{std::string_view("reproject fog history"), FroxelGpuStage::History},
        std::pair{std::string_view("integrate fog along Z"), FroxelGpuStage::Integration},
        std::pair{std::string_view("scene/fog-composite"), FroxelGpuStage::Composite}
    };
    RenderViewId viewId_;
    std::array<std::unique_ptr<FrameGpuTimer>, count> timers_;
    std::array<std::optional<FrameGpuTime>, count> completed_;
    std::vector<RenderGraph::PassGpuTiming> schedule_;
    std::uint64_t frame_ = 0;
};

// Halton(2,3) 前八项从索引 1 起。减去这个有限窗口的实际均值，完整循环没有固定方向的偏移。
static const std::array<glm::vec2, TemporalPhaseWindow::period> haltonJitterPixels = [] {
    const std::array<float, 8> xNumerators{8, 4, 12, 2, 10, 6, 14, 1};
    const std::array<float, 8> yNumerators{3, 6, 1, 4, 7, 2, 5, 8};
    std::array<glm::vec2, TemporalPhaseWindow::period> offsets;
    for (size_t i = 0; i < offsets.size(); ++i) {
        offsets[i] = {xNumerators[i] / 16.f - 57.f / 128.f, yNumerators[i] / 9.f - .5f};
    }
    return offsets;
}();

static float radicalInverse(std::size_t index, std::size_t base) {
    float offset = 0.f;
    float place = 1.f;
    for (; index != 0; index /= base) {
        place /= float(base);
        offset += place * float(index % base);
    }
    return offset - .5f;
}

Renderer::Renderer(RenderContext& renderContext, AssetManager& assetManager)
    : renderContext_(renderContext), assetManager_(assetManager), renderTargetPool_(renderContext), frameGraph_(&renderTargetPool_) {
    meshRenderer_.reset(new MeshRenderer(renderContext_, assetManager_));
    postProcessRenderer_.reset(new PostProcessRenderer(renderContext_, assetManager_));
    displayRenderer_.reset(new DisplayRenderer(renderContext_, assetManager_));
    resize(renderContext_.windowsWidth, renderContext_.windowsHeight);
}

Renderer::~Renderer() = default;

RendererMemory Renderer::memoryStats() const {
    RendererMemory result;
    result.scene = meshRenderer_->sceneAttachmentBytes();
    if (ssaaTarget_) result.scene += EstimateRenderTargetBytes(ssaaTarget_->desc());
    result.shadows = meshRenderer_->shadowAttachmentBytes();
    const auto& pool = renderTargetPool_.stats();
    result.poolInUse = pool.estimatedInUseBytes;
    result.poolIdle = pool.estimatedBytes - result.poolInUse;
    for (const auto& slot : viewHistories_) {
        for (const auto& sample : slot.second.phases.samples)
            if (sample) result.sceneHistory += EstimateRenderTargetBytes(sample->desc());
        for (const auto* pair : {&slot.second.gpu, &slot.second.feedback}) {
            for (const auto& target : pair->targets)
                if (target && target->isValid()) result.sceneHistory += EstimateRenderTargetBytes(target->desc());
        }
    }
    return result;
}

bool Renderer::registerDisplayEffect(DisplayEffect effect) {
    return displayRenderer_->registerEffect(std::move(effect));
}

bool Renderer::enableDisplayEffect(std::string_view id, bool enabled) {
    return displayRenderer_->enableEffect(id, enabled);
}

bool Renderer::unregisterDisplayEffect(std::string_view id) {
    return displayRenderer_->unregisterEffect(id);
}

ViewHistoryStatus Renderer::ViewHistory::match(RenderViewId requested, std::uint64_t world, bool fromScene, std::uint64_t cameraId) const {
    if (!(viewId == requested)) return ViewHistoryStatus::GenerationChanged;
    if (status != ViewHistoryStatus::Continuous) return status;
    if (!hasSubmittedHistory()) return ViewHistoryStatus::PreviousFrameNotSubmitted;
    if (worldKey != world) return ViewHistoryStatus::WorldChanged;
    if (sceneInput != fromScene) return ViewHistoryStatus::InputChanged;
    if (view.cameraId != cameraId) return ViewHistoryStatus::CameraChanged;
    return ViewHistoryStatus::Continuous;
}

bool Renderer::ViewHistory::prepareDisplayHistory(RenderContext& context, glm::ivec2 extent) {
    if (reconstruction == UpscalerMode::Taau) {
        return gpu.acquireWriteTarget(context, extent, false) && feedback.acquireWriteTarget(context, extent, true);
    }
    // 先为显示网格准备两类写目标，失败时保留已有的场景网格历史。
    SceneHistoryTargets displayCapture;
    SceneHistoryTargets displayFeedback;
    if (!displayCapture.acquireWriteTarget(context, extent, false) || !displayFeedback.acquireWriteTarget(context, extent, true))
        return false;
    gpu = std::move(displayCapture);
    feedback = std::move(displayFeedback);
    return true;
}

std::optional<glm::vec3> RenderedFrame::worldPositionFromDepth(glm::ivec2 pixel, float deviceDepth) const {
    if (!sceneDepth || pixel.x < 0 || pixel.y < 0 || !(deviceDepth >= 0.f && deviceDepth < 1.f))
        return std::nullopt;
    if (static_cast<std::uint32_t>(pixel.x) >= sceneDepth->width() ||
        static_cast<std::uint32_t>(pixel.y) >= sceneDepth->height()) return std::nullopt;
    const glm::vec2 extent(sceneDepth->width(), sceneDepth->height());
    const glm::vec2 stableUV = (glm::vec2(pixel) + .5f - jitterPixels) / extent;
    return view.worldPointFromNdc(2.f * glm::vec3(stableUV, deviceDepth) - 1.f);
}

namespace {
ExternalUpscalerKind externalKind(UpscalerMode mode) {
    switch (mode) {
    case UpscalerMode::Fsr: return ExternalUpscalerKind::Fsr;
    case UpscalerMode::Dlss: return ExternalUpscalerKind::Dlss;
    case UpscalerMode::Xess: return ExternalUpscalerKind::Xess;
    default: throw std::logic_error("Expected an external upscaler mode");
    }
}

UpscalerFallback externalFallback(ExternalUpscaleResult result) {
    switch (result) {
    case ExternalUpscaleResult::Success: return UpscalerFallback::None;
    case ExternalUpscaleResult::InputsUnavailable: return UpscalerFallback::ExternalInputsUnavailable;
    case ExternalUpscaleResult::InitializationFailed: return UpscalerFallback::ExternalInitializationFailed;
    case ExternalUpscaleResult::DispatchFailed: return UpscalerFallback::ExternalDispatchFailed;
    }
    return UpscalerFallback::ExternalDispatchFailed;
}
}

RenderGraphResourceHandle Renderer::ViewHistory::addExternalUpscale(RenderGraph& graph, RenderContext& context,
    const UpscaleFrameInput& input, float verticalFovRadians, float clipNear, bool continuousScene) {
    const bool reset = !continuousScene || std::abs(view.projectionNear() - clipNear) > 1e-5f ||
        externalResult != ExternalUpscaleResult::Success;
    externalResult = ExternalUpscaleResult::InputsUnavailable;
    if (!externalUpscaler) {
        externalResult = ExternalUpscaleResult::InitializationFailed;
        return {};
    }
    if (!input.hdr.isValid() || !input.depth.isValid() || !input.motion.isValid()) return {};

    const auto scene = graph.textureDescription(input.hdr);
    if (!scene) return {};
    const auto outputFormat = externalUpscaler->outputFormat(scene->format);
    if (!externalOutput || externalOutput->width() != input.displayExtent.x ||
        externalOutput->height() != input.displayExtent.y || externalOutput->desc().format != outputFormat) {
        TextureDesc desc;
        desc.width = input.displayExtent.x;
        desc.height = input.displayExtent.y;
        desc.format = outputFormat;
        desc.usage = externalUpscaler->outputUsage();
        desc.sampler.addressMode = SamplerAddressMode::ClampToEdge;
        desc.debugName = "external upscale output";
        externalOutput = context.createTexture(desc);
    }
    if (!externalOutput) return {};

    const auto output = graph.importTexture("external upscale output", *externalOutput);
    const auto outputAccess = externalUpscaler->outputAccess();
    std::vector<RenderGraphResourceAccess> resources{{input.hdr, TextureAccess::ShaderSample},
        {input.depth, TextureAccess::ShaderSample}, {input.motion, TextureAccess::ShaderSample}, {output, outputAccess}};
    if (input.reactiveMask.isValid()) resources.push_back(RenderGraphResourceAccess::sampleIfWritten(input.reactiveMask));
    graph.addPass("temporal.external", std::move(resources),
        [this, input, output, verticalFovRadians, clipNear, reset](RenderContext*, const RenderGraphPassInputs& inputs) {
            const auto* color = inputs.sampledTexture(input.hdr);
            const auto* depth = inputs.sampledTexture(input.depth);
            const auto* motion = inputs.sampledTexture(input.motion);
            const auto* target = inputs.storageImage(output);
            if (!color || !depth || !motion || !target) return RenderGraphPassResult::Skipped;
            const glm::vec2 jitterPixels = input.jitterUV * glm::vec2(input.sceneExtent);
            const auto* reactive = inputs.sampledTexture(input.reactiveMask);
            externalResult = externalUpscaler->dispatch({*color, *depth, *motion, reactive, *target,
                jitterPixels, input.deltaSeconds, 1.f, clipNear, Camera::farPlane, verticalFovRadians, reset});
            return externalResult == ExternalUpscaleResult::Success
                ? RenderGraphPassResult::Success : RenderGraphPassResult::Skipped;
        });
    return output;
}

RenderedFrame Renderer::renderFrame(const RenderFrameInput& input, const Camera& camera, const RenderFrameOptions& options) {
    return renderFrame(input, camera, options, false);
}

Renderer::PreparedView Renderer::prepareView(const RenderFrameInput& input, const RenderFrameOptions& options,
    bool sceneInput, RenderedFrame& frame) {
    frame.requestedUpscaler = options.upscaler;
    frame.requestedUpscalerAvailability = upscalerAvailability(frame.requestedUpscaler);
    auto reconstruction = frame.requestedUpscalerAvailability == UpscalerAvailability::Available
        ? frame.requestedUpscaler : UpscalerMode::NativeTaa;
    if ((reconstruction == UpscalerMode::Taau || isExternalUpscaler(reconstruction)) && frame.sceneExtent == displayExtent_) {
        reconstruction = UpscalerMode::NativeTaa;
        frame.upscalerFallback = UpscalerFallback::MatchingExtent;
    }
    if (!input.historyKey) {
        viewHistories_.erase(options.viewId.slot);
        frame.viewHistoryStatus = ViewHistoryStatus::UntrackedWorld;
        return {reconstruction};
    }

    auto [slot, inserted] = viewHistories_.try_emplace(options.viewId.slot);
    auto* history = &slot->second;
    if (inserted) history->viewId = options.viewId;
    if (reconstruction == UpscalerMode::Taau && !history->prepareDisplayHistory(renderContext_, displayExtent_)) {
        reconstruction = UpscalerMode::NativeTaa;
        frame.upscalerFallback = UpscalerFallback::HistoryTargetsUnavailable;
    }
    frame.viewHistoryStatus = options.resetMotionHistory ? ViewHistoryStatus::ExplicitReset :
        history->match(options.viewId, input.historyKey, sceneInput, frame.view.cameraId);
    if (frame.viewHistoryStatus == ViewHistoryStatus::Continuous && history->meshEditRevision != input.meshEditRevision)
        frame.viewHistoryStatus = ViewHistoryStatus::ExplicitReset;
    if (frame.viewHistoryStatus == ViewHistoryStatus::Continuous && history->reconstruction != reconstruction)
        frame.viewHistoryStatus = ViewHistoryStatus::ReconstructionChanged;
    if (history->reconstruction == UpscalerMode::Taau && reconstruction != UpscalerMode::Taau) {
        history->gpu = {};
        history->feedback = {};
    }
    if (history->reconstruction != reconstruction) {
        history->externalUpscaler.reset();
        history->externalOutput.reset();
        history->externalResult = ExternalUpscaleResult::InputsUnavailable;
    }
    if (history->reconstruction != reconstruction || !options.requestsTemporalReconstruction())
        history->phases = {};
    history->reconstruction = reconstruction;
    if (frame.viewHistoryStatus == ViewHistoryStatus::Continuous) {
        frame.previousStableView = history->view;
        frame.previousSampling = history->sampling;
    }
    const Texture2D* previousCapture = nullptr;
    const RenderTarget* previousFeedback = nullptr;
    if (frame.previousStableView && history->gpu.previousTarget()) {
        previousCapture = history->gpu.previousTarget()->colorTexture();
        if (options.needsTemporalResolve()) previousFeedback = history->feedback.previousTarget();
    }
    history->gpu.hasPrevious = false;
    history->feedback.hasPrevious = false;
    // 从这里到发布 HDR 之间的每个失败出口都会中断本槽，其他槽不受影响。
    history->viewId = options.viewId;
    history->scenePoses.clear();
    history->status = ViewHistoryStatus::PreviousFrameFailed;
    return {reconstruction, history, previousCapture, previousFeedback};
}

void Renderer::ViewHistory::recordScenePoses(const RenderFrameInput& input, bool rememberMotion,
    const RenderQueue* drawnQueue) {
    // 形变的历史姿态只能来自成功绘制的网格。纯 LOD 视图只需保存具备选级能力的实例。
    std::set<const MeshDeformationFrame*> drawnShapes;
    if (rememberMotion) scenePoses.reserve(input.instances.size());
    if (drawnQueue) {
        for (const auto index : drawnQueue->opaqueOrder) {
            const auto& item = drawnQueue->items[index];
            if (item.deformationFrame) drawnShapes.insert(item.deformationFrame.get());
        }
    }
    for (const auto& instance : input.instances) {
        if (!rememberMotion && !instance.lodPrimitive) continue;
        if (!instance.key || (instance.deformation && !drawnShapes.count(instance.deformation.get()))) continue;
        scenePoses.push_back({*instance.key, instance.worldMatrix, instance.meshResource, instance.motionGeneration,
            instance.range, instance.geometryRevision, instance.deformation, instance.selectedLevel});
    }
    // 场景槽的键唯一。挂接顺序通常已按键递增，重排或换父级后才需要重新排序。
    const auto byKey = [](const ScenePose& a, const ScenePose& b) { return a.key < b.key; };
    if (!std::is_sorted(scenePoses.begin(), scenePoses.end(), byKey))
        std::sort(scenePoses.begin(), scenePoses.end(), byKey);
}

const Renderer::ScenePose* Renderer::ViewHistory::findScenePose(InstanceKey key) const {
    const auto found = std::lower_bound(scenePoses.begin(), scenePoses.end(), key,
        [](const ScenePose& pose, InstanceKey target) { return pose.key < target; });
    return found != scenePoses.end() && found->key == key ? &*found : nullptr;
}

namespace {
// 建图时记录候选，执行后只发布真正参与合成的附件。句柄仅在本次帧图有效。
struct SceneAttachments {
    RenderGraphExportHandle depth, depthHierarchy, trace, opaque, reflectedOpaque;
    RenderGraphExportHandle volume, debugSlice, ao, aoHalf;

    SceneAttachments(RenderGraph& graph, const ScenePassOutput& scene, const RenderFrameOptions& options) {
        auto exportIfValid = [&graph](const char* name, RenderGraphResourceHandle resource) {
            return resource.isValid() ? graph.exportTexture(name, {resource}) : RenderGraphExportHandle{};
        };
        if (options.exportSceneDepth) depth = exportIfValid("frame scene depth", scene.singleSampleDepth);
        if (options.exportDepthHierarchy) depthHierarchy = exportIfValid("frame scene hi-z", scene.depthHierarchy);
        if (options.screenSpaceReflection.exportTrace)
            trace = exportIfValid("frame screen-space reflection trace", scene.reflectionTrace);
        debugSlice = exportIfValid("frame fog debug slice", scene.fogDebug);
        if (options.froxelFog.exportIntegrated)
            volume = exportIfValid("frame integrated fog volume", scene.integratedFog);
        if (options.exportOpaqueColor && scene.opaqueColor.isValid()) {
            opaque = exportIfValid("frame opaque HDR", scene.opaqueColor);
            reflectedOpaque = exportIfValid("frame reflected opaque HDR", scene.reflectedOpaqueColor);
        }
        if (scene.ambientOcclusion.isValid()) {
            ao = graph.exportTexture("frame ambient visibility", {scene.ambientOcclusion});
            aoHalf = graph.exportTexture("half scene ambient visibility", {scene.ambientOcclusionHalf});
        }
    }

    void publish(const RenderGraph& graph, const ScenePassOutput& sceneOutput, bool aoApplied, RenderedFrame& frame) const {
        frame.sceneDepth = graph.exportedTexture(depth);
        frame.sceneDepthHierarchy = graph.exportedTexture(depthHierarchy);
        frame.screenSpaceReflectionTrace = graph.exportedTexture(trace);
        frame.opaqueColor = graph.exportedTexture(frame.screenSpaceReflectionApplied ? reflectedOpaque : opaque);
        if (aoApplied) {
            frame.ambientOcclusion = graph.exportedTexture(ao);
            frame.ambientOcclusionHalf = graph.exportedTexture(aoHalf);
            if (frame.ambientOcclusion) frame.appliedScreenSpaceAo = sceneOutput.screenSpaceAoAlgorithm;
        }
    }

    void publishFog(const RenderGraph& graph, const FroxelFogOptions& fog,
        FroxelTemporalHistory* fogHistory, RenderedFrame& frame) const {
        if (frame.sceneFog == SceneFogStatus::Froxel) {
            frame.integratedFogVolume = graph.exportedTexture(volume);
            frame.froxelDebugColor = graph.exportedTexture(debugSlice);
        } else {
            frame.froxelFog.debugSlice.reset();
            if (fog.enabled && fog.temporal.requested())
                frame.froxelFog.temporal = FroxelTemporalStatus::Unavailable;
            // 投影计数只描述最终参与画面合成的体积阴影。
            frame.froxelFog.directionalShadowProjections = 0;
            frame.froxelFog.localShadowProjections = 0;
            if (fog.enabled && fog.directionalLighting.enabled)
                frame.froxelFog.directionalLighting = FroxelDirectionalLightingStatus::Unavailable;
            if (fog.enabled && fog.localLighting.enabled && fog.localLighting.maxLightsPerVoxel)
                frame.froxelFog.localLighting = FroxelLocalLightingStatus::Unavailable;
        }
        if (fogHistory) {
            fogHistory->finishFrame(frame.sceneFog == SceneFogStatus::Froxel &&
                (frame.froxelFog.temporal == FroxelTemporalStatus::Seeded || frame.froxelFog.temporal == FroxelTemporalStatus::Reprojected));
        }
    }
};
}

// 雾网格的预算以 SSAA 前的视口为准。按实际生效的倍率换算，包含分配失败后继续使用上一组附件的帧。
static void scaleFogTiles(FroxelFogOptions& fog, SsaaScale scale) {
    const auto scaled = [scale](std::uint32_t pixels) {
        constexpr auto limit = (std::numeric_limits<std::uint32_t>::max)();
        const auto value = std::ceil(double(pixels) * ssaaFactor(scale));
        return value >= limit ? limit : static_cast<std::uint32_t>(value);
    };
    fog.tileSize = scaled(fog.tileSize);
    fog.budgetTileLimit = scaled(fog.budgetTileLimit);
}

// D24 在 320 米处的深度步长约为 z²/(near·2²⁴)。空旷远景把步长从 61 毫米降到约 3 毫米。
// 使用固定档位，避免随视角逐帧改变深度量化。雾和光簇仍从物理近界开始积分。
static bool canTightenDepth(const RenderFrameInput& input, const CameraView& view, glm::ivec2 extent,
    float clipNear, bool alreadyTight) {
    if (input.instances.empty()) return false;
    // 包住所有可能被切掉的点，包含光栅两轴各半像素抖动。进出阈值不同，防止在边界反复切换。
    const glm::vec2 slopes = (1.f + 1.f / glm::vec2(extent)) / glm::vec2(view.projection[0][0], view.projection[1][1]);
    const float radius = clipNear * (std::max)(2.f, glm::length(glm::vec3(slopes, 1.f))) * (alreadyTight ? 1.25f : 1.5f);
    if (!std::isfinite(radius)) return false;
    const Bounds box{view.position - radius, view.position + radius};
    if (input.billboards) {
        for (const auto& sprite : *input.billboards) {
            const float reach = radius + 0.5f * glm::length(sprite.size);
            if (glm::all(glm::lessThanEqual(glm::abs(sprite.center - view.position), glm::vec3(reach)))) return false;
        }
    }
    for (const auto& instance : input.instances) {
        if (instance.deformation) return false;
        // 天空的几何只表示观察方向，盒面不限制近裁面。
        if (instance.skybox) continue;
        const auto bounds = instance.localBounds.transformed(instance.worldMatrix);
        if (!bounds.isValid()) return false;
        if (glm::any(glm::lessThan(bounds.max, box.min)) || glm::any(glm::greaterThan(bounds.min, box.max))) continue;
        const auto& mesh = instance.geometry;
        if (!mesh || mesh->resource != instance.meshResource || !mesh->bvh ||
            mesh->bvh->mayOverlap(*mesh, instance.worldMatrix, box)) return false;
    }
    return true;
}

struct Renderer::RasterPlan {
    CameraView rasterView;
    UpscaleFrameInput upscale;
    glm::ivec2 historyExtent{};
    glm::vec2 extentRatio{};
    float materialMipBias = 0.f;
    bool useTemporalUpscale = false;
    bool useExternalUpscale = false;
    std::size_t jitterIndex = 0;
    std::size_t jitterPhaseCount = 0;
    FroxelTemporalHistory* fogHistory = nullptr;
};

Renderer::RasterPlan Renderer::planRaster(const RenderFrameOptions& options, const PreparedView& prepared, RenderedFrame& frame) {
    RasterPlan plan;
    const auto extent = frame.sceneExtent;
    const auto& [reconstruction, history, previousCapture, previousFeedback] = prepared;
    auto& upscaleInput = plan.upscale;
    upscaleInput.sceneExtent = extent;
    upscaleInput.displayExtent = displayExtent_;
    const bool continuousScene = frame.previousStableView.has_value();
    upscaleInput.resetHistory = previousFeedback == nullptr;
    upscaleInput.displayExposure = options.display.effectiveExposure();
    if (continuousScene) {
        const double elapsed = double(options.time) - history->timeSeconds;
        if (std::isfinite(elapsed) && elapsed > 0.0) upscaleInput.deltaSeconds = elapsed;
    }
    plan.useTemporalUpscale = history && reconstruction == UpscalerMode::Taau;
    plan.useExternalUpscale = history && isExternalUpscaler(reconstruction);
    plan.historyExtent = plan.useTemporalUpscale ? upscaleInput.displayExtent : upscaleInput.sceneExtent;
    plan.extentRatio = glm::vec2(upscaleInput.sceneExtent) / glm::vec2(upscaleInput.displayExtent);
    // 以两轴中较小的放大量补偿纹理细节，极低倍率时限制偏移以控制纹理闪烁。
    plan.materialMipBias = (plan.useTemporalUpscale || plan.useExternalUpscale)
        ? std::clamp(std::log2((std::max)(plan.extentRatio.x, plan.extentRatio.y)), -1.5f, 0.f) : 0.f;
    const auto subpixel = [](float offset) {
        return std::isfinite(offset) ? std::clamp(offset, -.5f, .5f) : 0.f;
    };
    plan.jitterIndex = continuousScene ? history->nextJitterSample : 0;
    plan.jitterPhaseCount = haltonJitterPixels.size();
    if (options.needsHaltonJitter()) {
        if (plan.useExternalUpscale) {
            // 输出相对场景的每轴倍率越大，时域放大器越需要多帧覆盖输出像素。
            const double ratio = (std::max)(double(displayExtent_.x) / extent.x, double(displayExtent_.y) / extent.y);
            plan.jitterPhaseCount = static_cast<std::size_t>(std::ceil(8.0 * ratio * ratio));
            const auto sample = plan.jitterIndex + 1;
            frame.jitterPixels = {radicalInverse(sample, 2), radicalInverse(sample, 3)};
        } else if (history) {
            frame.jitterPixels = haltonJitterPixels[plan.jitterIndex];
        }
    } else {
        frame.jitterPixels = {subpixel(options.jitterPixels.x), subpixel(options.jitterPixels.y)};
    }
    upscaleInput.jitterUV = frame.jitterPixels / glm::vec2(upscaleInput.sceneExtent);
    plan.rasterView = frame.view;
    if (frame.jitterPixels != glm::vec2(0.f)) {
        glm::mat4 shift(1.f);
        shift[3].x = 2.f * upscaleInput.jitterUV.x;
        shift[3].y = 2.f * upscaleInput.jitterUV.y;
        plan.rasterView.projection = shift * frame.view.projection;
    }
    if (history && options.froxelFog.enabled && options.froxelFog.temporal.requested()) {
        if (!history->fogHistory) history->fogHistory = std::make_unique<FroxelTemporalHistory>();
        plan.fogHistory = history->fogHistory.get();
        // 未填写时钟的帧仍可依靠视图连续性。显式的时间倒退或长暂停清空介质历史。
        const bool timeContinuous = options.time == history->timeSeconds ||
            (upscaleInput.deltaSeconds > 0.0 && upscaleInput.deltaSeconds <= .5);
        plan.fogHistory->beginFrame(continuousScene && timeContinuous, options.froxelFog.imageBudgetBytes);
    } else if (history) {
        history->fogHistory.reset();
    }
    return plan;
}

struct Renderer::TemporalPasses {
    UpscaleFrameInput upscale;
    RenderGraphResourceHandle capture, feedbackMotion;
    RenderGraphExportHandle captureExport, velocityExport, validityExport, foregroundMotionExport;
    RenderGraphExportHandle normalExport, reactiveMaskExport;
    ReprojectionExports reprojection;
    TemporalResolveExports resolved;
    std::optional<TemporalReactiveInputs> reactive;
    UpscaleOutput upscalerOutput;
    std::optional<ShutterBlurInputs> shutter;
};

Renderer::TemporalPasses Renderer::scheduleTemporal(const ScenePassOutput& sceneOutput,
    const RenderFrameOptions& options, const PreparedView& prepared, const RasterPlan& plan,
    const RenderedFrame& frame, float verticalFov) {
    const auto& [reconstruction, history, previousCapture, previousFeedback] = prepared;
    const bool continuousScene = frame.previousStableView.has_value();
    const bool useTemporal = options.requestsTemporalReconstruction();
    const auto extent = frame.sceneExtent;
    TemporalPasses temporal;
    auto& upscaleInput = temporal.upscale;
    upscaleInput = plan.upscale;
    upscaleInput.hdr = sceneOutput.hdr;
    upscaleInput.depth = sceneOutput.singleSampleDepth;
    // 快门在未抖动的单采样网格工作，让颜色、深度和速度对齐。
    const bool useShutter = options.usesShutterBlur() && frame.jitterPixels == glm::vec2(0.f) && !useTemporal &&
        upscaleInput.deltaSeconds > 0.0 && options.shutterBlur.enabled();
    if (sceneOutput.surfaceQueue && ((history && useTemporal) || useShutter)) {
        upscaleInput.reactiveCoverage = transparentHistoryBounds(*sceneOutput.surfaceQueue, frame.view.viewProjection(), extent);
    }
    if (history) {
        if ((options.captureSceneHistory || options.needsReprojectedHistory()) && upscaleInput.depth.isValid()) {
            temporal.capture = historyCapture_.addPass(frameGraph_, renderContext_, assetManager_.getShaderLibrary(),
                history->gpu, upscaleInput, plan.historyExtent, frame.view.projection);
            if (temporal.capture.isValid()) temporal.captureExport = frameGraph_.exportTexture("captured scene history", {temporal.capture});
        } else {
            history->gpu = {};
        }
    }
    auto velocity = sceneOutput.velocity;
    if ((options.needsSceneVelocity() || useShutter) && sceneOutput.surfaceQueue) {
        if (!velocity.velocity.isValid()) {
            velocity = addSceneVelocityPass(frameGraph_, assetManager_.getShaderLibrary(), sceneOutput.surfaceQueue,
                extent, plan.rasterView, frame.view, frame.previousStableView,
                options.needsForegroundMotion() || options.needsDepthValidatedHistory(), plan.materialMipBias);
        }
        upscaleInput.motion = velocity.velocity;
        upscaleInput.motionValidity = velocity.validity;
        if (upscaleInput.motion.isValid()) {
            temporal.velocityExport = frameGraph_.exportTexture("frame scene velocity", {upscaleInput.motion});
            temporal.validityExport = frameGraph_.exportTexture("frame velocity validity", {upscaleInput.motionValidity});
            if (options.needsForegroundMotion() && velocity.hasPreviousDepth) {
                const auto foreground = historyCapture_.addForegroundMotion(frameGraph_, renderContext_, assetManager_.getShaderLibrary(),
                    upscaleInput.depth, upscaleInput.motion, upscaleInput.motionValidity, extent, frame.view.projection);
                if (foreground.isValid()) temporal.foregroundMotionExport = frameGraph_.exportTexture("nearest foreground motion", {foreground});
                if (useTemporal) temporal.feedbackMotion = foreground;
            }
            if (!useTemporal && velocity.hasPreviousDepth) temporal.feedbackMotion = upscaleInput.motion;
            // 仅支持速度的程序仍可回查原始捕获，其反馈目标将在执行图之前释放。
            const auto* source = previousFeedback && temporal.feedbackMotion.isValid() ? previousFeedback->colorTexture() : previousCapture;
            if (options.needsReprojectedHistory() && source && temporal.capture.isValid()) {
                const bool useForeground = useTemporal && temporal.feedbackMotion.isValid();
                temporal.reprojection = historyCapture_.addReprojection(frameGraph_, assetManager_.getShaderLibrary(), *source, temporal.capture,
                    useForeground ? temporal.feedbackMotion : upscaleInput.motion, upscaleInput.motionValidity, upscaleInput.jitterUV,
                    options.needsDepthValidatedHistory() && velocity.hasPreviousDepth, options.needsColorClippedHistory(), useForeground);
                if (options.exportReprojectedHistory || options.exportDepthValidatedHistory ||
                    options.exportColorClippedHistory || options.exportTemporalResolve)
                    temporal.reprojection.retainForInspection(frameGraph_);
            }
        }
    }
    if (history) {
        if (options.needsTemporalResolve() && temporal.capture.isValid() && temporal.feedbackMotion.isValid()) {
            if (useTemporal) {
                temporal.reactive = TemporalReactiveInputs{temporal.reprojection.rawInput, upscaleInput.reactiveCoverage, history->transparentBounds};
                if (previousFeedback && frame.previousStableView) {
                    temporal.reactive->coverageHistory = temporal.reprojection.previousInput;
                    temporal.reactive->stationaryCamera = frame.previousStableView->view == frame.view.view &&
                        frame.previousStableView->projection == frame.view.projection;
                }
                // 自定义着色器未承诺写入覆盖率，不能把其未定义的附件值当作可见性。
                const auto& queue = sceneOutput.surfaceQueue;
                const auto builtin = [&](std::size_t index) {
                    return queue->items[index].shader().name == ShaderLibrary::DefaultLitShaderName();
                };
                if (queue && !queue->transparentOrder.empty() &&
                    std::all_of(queue->transparentOrder.begin(), queue->transparentOrder.end(), builtin) &&
                    std::all_of(queue->opaqueOrder.begin(), queue->opaqueOrder.end(), builtin)) {
                    temporal.reactive->currentMask = historyCapture_.addVisibleTransparency(frameGraph_, renderContext_,
                        assetManager_.getShaderLibrary(), history->feedback, sceneOutput.emissiveMask, plan.historyExtent, upscaleInput.jitterUV);
                }
                if (previousFeedback && history->feedback.hasPreviousCoverage) {
                    const auto& mask = history->feedback.coverage[1 - history->feedback.writeIndex];
                    temporal.reactive->previousMask = frameGraph_.importInitializedTexture("previous visible transparency", *mask->colorTexture());
                }
                // 相机发生微小位移时，远景仍可能在整轮抖动内保持同一覆盖率。由着色器逐像素验证。
                if (!plan.useExternalUpscale && queue && temporal.reactive->coverageHistory.isValid()) {
                    const float drift = history->phases.updateTransparency(*queue, frame.view, *frame.previousStableView, plan.historyExtent);
                    // 单帧回查与整轮平均使用不同位移预算，透明层和背景各允许四分之一像素。
                    temporal.reactive->slowTransparency = drift < 0.25f;
                    temporal.reactive->phases = historyCapture_.addPhase(frameGraph_, renderContext_, assetManager_.getShaderLibrary(),
                        history->phases, temporal.capture, temporal.feedbackMotion, upscaleInput, plan.historyExtent, *temporal.reactive,
                        drift < TemporalPhaseWindow::maxDrift);
                }
            }
            temporal.resolved = historyCapture_.addResolve(frameGraph_, renderContext_, assetManager_.getShaderLibrary(), history->feedback,
                temporal.capture, temporal.reprojection.clippedInput, temporal.feedbackMotion, previousFeedback,
                plan.historyExtent, upscaleInput, temporal.reactive);
        } else {
            history->feedback = {};
        }
    }
    if (options.exportNormalRoughness && sceneOutput.normalRoughness.isValid())
        temporal.normalExport = frameGraph_.exportTexture("frame normal roughness", {sceneOutput.normalRoughness});
    if (useTemporal && temporal.resolved.resolvedInput.isValid()) {
        temporal.upscalerOutput = historyCapture_.addSceneColor(frameGraph_, assetManager_.getShaderLibrary(), temporal.resolved.resolvedInput,
            upscaleInput, plan.historyExtent, plan.useTemporalUpscale);
    }
    if (plan.useExternalUpscale) {
        if (!history->externalUpscaler) {
            history->externalUpscaler = renderContext_.createExternalUpscaler(externalKind(reconstruction));
        }
        if (history->externalUpscaler) {
            upscaleInput.reactiveMask = historyCapture_.addExternalReactiveMask(frameGraph_, renderContext_,
                assetManager_.getShaderLibrary(), upscaleInput, history->externalUpscaler->reactiveMaskGrid());
        }
        const auto externalOutput = history->addExternalUpscale(frameGraph_, renderContext_, upscaleInput,
            glm::radians(verticalFov), frame.view.projectionNear(), continuousScene);
        if (externalOutput.isValid()) temporal.upscalerOutput = {externalOutput, displayExtent_, temporal.upscalerOutput.hdr};
    }
    if (useShutter && upscaleInput.motion.isValid() && upscaleInput.motionValidity.isValid()) {
        const auto& transparent = upscaleInput.reactiveCoverage;
        temporal.shutter = ShutterBlurInputs{upscaleInput.motion, upscaleInput.motionValidity,
            {frame.view.projection[2][2], frame.view.projection[3][2]},
            {transparent.minUV, transparent.maxUV},
            float((std::min)(double(options.shutterBlur.shutterSeconds) / (std::max)(upscaleInput.deltaSeconds, 1e-6), 1e6)),
            frame.appliedSsaa == SsaaScale::Off ? glm::vec2(1.f) : plan.extentRatio};
    }
    if (upscaleInput.reactiveMask.isValid())
        temporal.reactiveMaskExport = frameGraph_.exportTexture("frame external reactive mask", {upscaleInput.reactiveMask});
    return temporal;
}

struct Renderer::DisplayPasses {
    ViewExposure* viewExposure = nullptr;
    ExposureFrameOutput exposure;
    DepthOfFieldOutput dof;
    RenderGraphResourceHandle filtered, displayDiagnostic;
    RenderGraphExportHandle hdrExport, displayExport, cocExport, exposureExport;
};

Renderer::DisplayPasses Renderer::scheduleDisplay(const ScenePassOutput& sceneOutput, const TemporalPasses& temporal,
    const RenderFrameOptions& options, const RenderedFrame& frame, std::uint64_t worldKey, bool sceneInput) {
    const auto& upscaleInput = temporal.upscale;
    const auto extent = frame.sceneExtent;
    DisplayPasses display;
    const bool automatic = options.display.enabled && options.display.autoExposure.enabled;
    if (automatic) {
        auto& slot = viewExposures_[options.viewId.slot];
        const bool sameView = slot.exposure && slot.viewId == options.viewId && slot.worldKey == worldKey &&
            slot.cameraId == frame.view.cameraId && slot.sceneInput == sceneInput;
        if (!sameView) {
            slot = {options.viewId, worldKey, frame.view.cameraId, sceneInput,
                std::make_unique<ViewExposure>(renderContext_, assetManager_.getShaderLibrary())};
        }
        display.viewExposure = slot.exposure.get();
        const bool keepExposure = sameView && !options.resetMotionHistory &&
            frame.viewHistoryStatus != ViewHistoryStatus::PreviousFrameFailed;
        display.exposure = display.viewExposure->schedule(frameGraph_, sceneOutput.hdr, options.display.autoExposure, options.time,
            keepExposure, options.display.effectiveExposure());
    } else if (const auto slot = viewExposures_.find(options.viewId.slot);
        slot != viewExposures_.end() && slot->second.viewId == options.viewId) {
        viewExposures_.erase(slot);
    }
    FrameColorCoordinates colorCoordinates;
    const bool ssaa = frame.appliedSsaa != SsaaScale::Off;
    const auto lensExtent = ssaa ? extent : displayExtent_;
    auto hdrOutputs = postProcessRenderer_->render(frameGraph_, sceneOutput, options, frame.view,
        temporal.upscalerOutput, upscaleInput.jitterUV,
        temporal.shutter, options.depthOfField.enabled ? &colorCoordinates : nullptr, ssaa ? displayExtent_ : glm::ivec2(0));
    display.dof = postProcessRenderer_->addDepthOfField(frameGraph_, hdrOutputs, sceneOutput.singleSampleDepth,
        colorCoordinates, lensExtent, displayExtent_, upscaleInput.jitterUV,
        frame.view, options.depthOfField);
    if (display.dof.color.isValid()) hdrOutputs.push_back(display.dof.color);
    if (display.dof.circleOfConfusion.isValid())
        display.cocExport = frameGraph_.exportTexture("signed circle of confusion", {display.dof.circleOfConfusion});
    displayRenderer_->addRegisteredEffects(frameGraph_, hdrOutputs, lensExtent,
        DisplayEffectStage::HdrLens, sceneOutput.singleSampleDepth, display.exposure.state);
    if (ssaa) {
        display.filtered = postProcessRenderer_->resolveSsaa(frameGraph_, hdrOutputs, *ssaaTarget_, options.ssaa.filter);
        hdrOutputs.push_back(display.filtered);
    }
    auto displayOutputs = displayRenderer_->render(frameGraph_, hdrOutputs,
        displayExtent_.x, displayExtent_.y, options.display, display.exposure.state, options.time);
    displayRenderer_->addRegisteredEffects(frameGraph_, displayOutputs, displayExtent_,
        DisplayEffectStage::LinearDisplay, sceneOutput.singleSampleDepth, display.exposure.state);
    if (display.exposure.state.isValid() && options.display.exportExposureState)
        display.exposureExport = frameGraph_.exportTexture("frame adapted exposure", {display.exposure.state});
    if (options.requestsTemporalReconstruction() && options.display.enabled && options.temporalDebug != TemporalDebugView::Off) {
        const TemporalDebugInputs debug{sceneOutput.hdr, temporal.capture, temporal.feedbackMotion, temporal.reprojection.rawInput,
            temporal.reprojection.validatedInput, temporal.reprojection.clippedInput, temporal.resolved.feedbackInput};
        display.displayDiagnostic = displayRenderer_->addTemporalDebug(frameGraph_, options.temporalDebug, debug,
            upscaleInput.displayExtent, upscaleInput.jitterUV, upscaleInput.displayExposure, !upscaleInput.resetHistory);
        if (display.displayDiagnostic.isValid()) displayOutputs.push_back(display.displayDiagnostic);
    }
    display.hdrExport = frameGraph_.exportTexture("frame HDR", std::move(hdrOutputs));
    display.displayExport = frameGraph_.exportTexture("frame display", std::move(displayOutputs));
    return display;
}

void Renderer::publishDisplay(const DisplayPasses& display, const ScenePassOutput& sceneOutput,
    const RenderFrameOptions& options, RenderedFrame& frame) {
    frame.displayColor = frameGraph_.exportedTexture(display.displayExport);
    frame.presentationDither = frame.displayColor && options.display.dither;
    // 时域诊断是最后一个显示候选，写出时优先于常规色调映射。
    const bool diagnosticSelected = display.displayDiagnostic.isValid() && frameGraph_.wasWritten(display.displayDiagnostic);
    displayRenderer_->finish(frameGraph_);
    if (!diagnosticSelected) {
        frame.sceneGrade = displayRenderer_->appliedSceneGrade();
        if (frame.displayColor) frame.appliedToneCurve = options.display.toneCurve;
        frame.displayLensApplied = displayRenderer_->appliedLens(frameGraph_);
        frame.displayLensRemapsCoordinates = frame.displayLensApplied && displayRenderer_->lensRemapsCoordinates();
    }
    if (options.depthOfField.enabled) {
        if (display.dof.color.isValid() && frameGraph_.wasWritten(display.dof.color)) {
            frame.depthOfField = DepthOfFieldStatus::Applied;
            frame.circleOfConfusion = frameGraph_.exportedTexture(display.cocExport);
        } else {
            frame.depthOfField = sceneOutput.singleSampleDepth.isValid()
                ? DepthOfFieldStatus::Unavailable : DepthOfFieldStatus::NoSingleSampleDepth;
        }
    }
    if (diagnosticSelected) {
        frame.exposure = ExposureStatus::DisplayDiagnostic;
    } else if (display.viewExposure) {
        if (displayRenderer_->sampledExposureState()) {
            frame.exposure = display.exposure.meter == LuminanceMeterPath::Histogram ?
                ExposureStatus::HistogramState : ExposureStatus::RasterState;
            frame.exposureState = frameGraph_.exportedTexture(display.exposureExport);
        } else {
            frame.exposure = ExposureStatus::Unavailable;
        }
    }
}

void Renderer::publishTemporal(const TemporalPasses& temporal, const PreparedView& prepared,
    const RasterPlan& plan, const RenderFrameOptions& options, RenderedFrame& frame) {
    const auto reconstruction = prepared.reconstruction;
    const auto* history = prepared.history;
    const bool useTemporal = options.requestsTemporalReconstruction();
    frame.sceneVelocity = frameGraph_.exportedTexture(temporal.velocityExport);
    frame.sceneVelocityValidity = frameGraph_.exportedTexture(temporal.validityExport);
    frame.foregroundMotion = frameGraph_.exportedTexture(temporal.foregroundMotionExport);
    frame.externalReactiveMask = frameGraph_.exportedTexture(temporal.reactiveMaskExport);
    frame.sceneNormalRoughness = frameGraph_.exportedTexture(temporal.normalExport);
    if (plan.useExternalUpscale && history->externalResult != ExternalUpscaleResult::Success) {
        frame.upscalerFallback = externalFallback(history->externalResult);
        if (frameGraph_.wasWritten(temporal.upscalerOutput.fallback) || frameGraph_.wasWritten(temporal.upscalerOutput.hdr))
            frame.appliedUpscaler = UpscalerMode::NativeTaa;
    } else if (temporal.upscalerOutput.hdr.isValid() && frameGraph_.wasWritten(temporal.upscalerOutput.hdr)) {
        frame.appliedUpscaler = reconstruction;
    } else if (useTemporal) {
        frame.upscalerFallback = history ? UpscalerFallback::ReconstructionUnavailable : UpscalerFallback::UntrackedWorld;
    }
    frame.nativeTaaApplied = frame.appliedUpscaler == UpscalerMode::NativeTaa;
}

void Renderer::commitHistory(const RenderFrameInput& input, const ScenePassOutput& sceneOutput,
    const TemporalPasses& temporal, const PreparedView& prepared, const RasterPlan& plan,
    const RenderFrameOptions& options, bool sceneInput, RenderedFrame& frame) {
    auto* history = prepared.history;
    const auto& upscaleInput = temporal.upscale;
    if (history) {
        frame.currentSceneHistory = frameGraph_.exportedTexture(temporal.captureExport);
        if (frame.currentSceneHistory) {
            frame.previousSceneHistory = prepared.previousCapture;
            frame.reprojectedSceneHistory = frameGraph_.exportedTexture(temporal.reprojection.raw);
            frame.depthValidatedSceneHistory = frameGraph_.exportedTexture(temporal.reprojection.depthValidated);
            frame.colorClippedSceneHistory = frameGraph_.exportedTexture(temporal.reprojection.colorClipped);
            history->gpu.commit();
            frame.temporalResolvedHistory = frameGraph_.exportedTexture(temporal.resolved.colorDepth);
            frame.temporalFeedback = frameGraph_.exportedTexture(temporal.resolved.feedback);
            if (frame.temporalResolvedHistory && frame.temporalFeedback) {
                history->feedback.commit(temporal.reactive && temporal.reactive->currentMask.isValid() &&
                    frameGraph_.wasWritten(temporal.reactive->currentMask));
                if (temporal.reactive) history->transparentBounds = temporal.reactive->current;
            }
        }
        // 相机移动、跳帧或任一必要输出失败都打断周期，旧槽不可作为新窗口的样本。
        history->phases.commit(frame.temporalFeedback && temporal.reactive && temporal.reactive->phases.current.isValid() &&
            frameGraph_.wasWritten(temporal.reactive->phases.current));
        history->view = frame.view;
        history->timeSeconds = options.time;
        history->submission = renderContext_.recordingSubmission();
        history->sampling = {frame.jitterPixels, upscaleInput.sceneExtent, upscaleInput.displayExposure};
        history->worldKey = input.historyKey;
        history->meshEditRevision = input.meshEditRevision;
        history->sceneInput = sceneInput;
        history->status = ViewHistoryStatus::Continuous;
        if (sceneInput) {
            const bool rememberMotion = frame.sceneVelocity || options.usesShutterBlur();
            const auto* drawnQueue = lastRenderGraphStats_.failedPassCount == 0 ? sceneOutput.surfaceQueue.get() : nullptr;
            history->recordScenePoses(input, rememberMotion, drawnQueue);
        }
        history->nextJitterSample = options.needsHaltonJitter() ? (plan.jitterIndex + 1) % plan.jitterPhaseCount : 0;
        lastMotionView_ = options.viewId;
    }
}

RenderedFrame Renderer::renderFrame(const RenderFrameInput& input, const Camera& camera,
    RenderFrameOptions options, bool sceneInput, GraphProfiler* profiler) {
    applyVolumeProfiles(options, camera.position());
    lastClusterLights_.reset();
    lastReflectionMeasurement_.reset();
    RenderedFrame frame;
    frame.requestedSceneSamples = options.sceneSamples;
    const bool targetsReady = updateResolution(options, frame);
    if (frame.appliedSsaa != SsaaScale::Off) {
        options.ssaa.scale = frame.appliedSsaa;
        scaleFogTiles(options.froxelFog, frame.appliedSsaa);
    }
    // 每 500 毫秒检查一次外部着色器文件。重编译成功后原子替换程序，失败则保留上一版。
    assetManager_.getShaderLibrary().updateHotReload();
    frameGraph_.clear();
    const bool continuesMotionView = lastMotionView_ && *lastMotionView_ == options.viewId;
    lastMotionView_.reset();
    const auto extent = meshRenderer_->targetExtent();
    if (!meshRenderer_->hasValidTarget()) return frame;
    renderContext_.beginViewParameters();
    frame.sceneExtent = extent;
    frame.displayExtent = displayExtent_;
    frame.dynamicResolution = dynamicResolution_.status(gpuTimer_ != nullptr);
    // 整数化场景网格会略微改变其宽高比，投影仍以最终显示网格为准。
    const float aspect = static_cast<float>(displayExtent_.x) / displayExtent_.y;
    frame.view = camera.getView(aspect);
    const auto prepared = prepareView(input, options, sceneInput, frame);
    constexpr float distantNear = 2.f;
    const bool alreadyTight = frame.previousStableView && frame.previousStableView->projectionNear() > 1.f;
    if (canTightenDepth(input, frame.view, extent, distantNear, alreadyTight))
        frame.view = camera.getView(aspect, distantNear);
    if (!continuesMotionView || !frame.previousStableView) postProcessRenderer_->invalidateMotionHistory();
    const auto plan = planRaster(options, prepared, frame);

    const auto sceneOutput = meshRenderer_->render(input, plan.rasterView, frameGraph_, options, plan.materialMipBias, &frame.view,
        plan.fogHistory, glm::vec2(displayExtent_) / glm::vec2(extent),
        frame.previousStableView ? &*frame.previousStableView : nullptr);
    const auto temporal = scheduleTemporal(sceneOutput, options, prepared, plan, frame, camera.verticalFov());
    const auto display = scheduleDisplay(sceneOutput, temporal, options, frame, input.historyKey, sceneInput);
    const SceneAttachments attachments(frameGraph_, sceneOutput, options);

    // 计时覆盖帧图的 GPU 命令。窗口呈现、工作台和 CPU 端建图在区间之外。
    FrameTimingScope timing(targetsReady && options.dynamicResolution.enabled ? gpuTimer_.get() : nullptr,
        dynamicResolution_.timingTag());
    FroxelProfile* fogProfile = nullptr;
    if (options.froxelFog.enabled && options.froxelFog.measureGpu) {
        auto& slot = fogProfiles_[options.viewId.slot];
        if (!slot || !(slot->viewId() == options.viewId)) {
            slot = std::make_unique<FroxelProfile>(renderContext_, options.viewId);
        }
        fogProfile = slot.get();
    } else if (const auto slot = fogProfiles_.find(options.viewId.slot);
        slot != fogProfiles_.end() && slot->second->viewId() == options.viewId) {
        fogProfiles_.erase(slot);
    }
    FrameTimingScope graphTiming(profiler ? profiler->graphTimer() : nullptr, profiler ? profiler->frame() : 0);
    const std::vector<RenderGraph::PassGpuTiming> noTimings;
    const bool graphValid = frameGraph_.executeForOutputs(&renderContext_,
        fogProfile ? fogProfile->beginFrame(*meshRenderer_) : noTimings, profiler);
    const bool sceneWritten = graphValid && frameGraph_.wasWritten(sceneOutput.hdr);
    frame.color = sceneWritten ? frameGraph_.exportedTexture(display.hdrExport) : nullptr;
    if (frame.color) frame.hdrResourceName = frameGraph_.exportedTextureName(display.hdrExport);
    if (frame.appliedSsaa != SsaaScale::Off && !frameGraph_.wasWritten(display.filtered)) {
        // 解析回调异常时，显示阶段仍可从本帧较早的 HDR 候选采样，不沿用旧的低通结果。
        frame.ssaaFallback = SsaaFallback::Resolve;
        frame.appliedSsaa = SsaaScale::Off;
    }
    graphTiming.finish(frame.color != nullptr);
    timing.finish(frame.color != nullptr);
    lastRenderGraphStats_ = frameGraph_.stats();
    if (display.viewExposure) display.viewExposure->finish(frameGraph_, sceneWritten ? display.exposure : ExposureFrameOutput{}, options.time);
    if (!graphValid) return {};

    if (!sceneWritten) {
        meshRenderer_->handleUnwrittenScene(frameGraph_, sceneOutput);
        return {};
    }
    publishDisplay(display, sceneOutput, options, frame);
    frame.localShadows = meshRenderer_->localShadowStats();
    frame.localLights = meshRenderer_->localLightStats();
    lastClusterLights_ = sceneOutput.clusterLights;
    lastReflectionMeasurement_ = sceneOutput.reflectionMeasurement;
    frame.screenSpaceReflectionApplied = meshRenderer_->screenSpaceReflectionApplied();
    frame.sceneFog = meshRenderer_->sceneFogStatus();
    frame.froxelFog = meshRenderer_->froxelFogStats();
    if (fogProfile) frame.froxelFog.gpu = fogProfile->stats();
    attachments.publish(frameGraph_, sceneOutput, meshRenderer_->ambientOcclusionApplied(), frame);
    attachments.publishFog(frameGraph_, options.froxelFog, plan.fogHistory, frame);
    frame.transparentTransmissionDraws = meshRenderer_->transparentTransmissionDraws();
    frame.weightedTransparencyDraws = meshRenderer_->weightedTransparencyDraws();
    frame.transparentFogDraws = meshRenderer_->transparentFogDraws();
    frame.sceneSamples = meshRenderer_->sceneSamples();
    frame.sceneDepthResolved = frame.sceneSamples > 1 && sceneOutput.singleSampleDepth.isValid();
    frame.sceneSampleFallback = meshRenderer_->sceneSampleFallback();
    publishTemporal(temporal, prepared, plan, options, frame);
    frame.sceneAttachmentBytes = meshRenderer_->sceneAttachmentBytes();
    if (!frame.color) return {};
    commitHistory(input, sceneOutput, temporal, prepared, plan, options, sceneInput, frame);
    return frame;
}

void Renderer::resize(int width, int height) {
    if (width <= 0 || height <= 0) return;
    const auto previousDisplayRequest = requestedDisplayExtent_;
    requestedDisplayExtent_ = {width, height};
    if (appliedSsaa_ != SsaaScale::Off) return;
    if (!synchronizeTargets(appliedRenderScale_)) {
        // 显示目标申请失败后由宿主重试 resize，后续场景提交仍沿用当前显示尺寸。
        requestedDisplayExtent_ = previousDisplayRequest;
        return;
    }
    renderContext_.windowsWidth = displayExtent_.x;
    renderContext_.windowsHeight = displayExtent_.y;
}

SsaaFallback Renderer::prepareSsaa(SsaaScale scale, std::uint64_t budget, RenderedFrame& frame) {
    if (renderContext_.backend() != RenderBackend::OpenGL) return SsaaFallback::Backend;
    if (!maxSsaaDimension_) {
        if (const auto device = renderContext_.deviceInfo()) maxSsaaDimension_ = device->maxTexture2DDimension;
    }
    const auto internal = ssaaExtent(requestedDisplayExtent_, scale, maxSsaaDimension_);
    if (internal.x <= 0 || internal.y <= 0) return SsaaFallback::Dimension;
    // 为每个场景像素预留 12 个 RGBA32F 等价附件，显示侧另留解析和映射两张。
    // 这是本视口目标的规划峰值，资产、其他视口和驱动的临时工作区由设备另行管理。
    const auto peak = std::uint64_t(internal.x) * internal.y * 192 +
        std::uint64_t(requestedDisplayExtent_.x) * requestedDisplayExtent_.y * 32;
    if (scale == frame.requestedSsaa) frame.ssaaPeakBytes = peak;
    if (peak > budget) return SsaaFallback::Budget;
    if (!postProcessRenderer_->prepareSsaa()) return SsaaFallback::Shader;

    // 先申请显示网格的解析附件，最后才尝试原子替换整组场景颜色、发光与深度。
    std::unique_ptr<RenderTarget> candidate;
    if (!ssaaTarget_ || displayExtent_ != requestedDisplayExtent_) {
        RenderTargetDesc desc;
        desc.debugName = "post/ssaa";
        desc.width = requestedDisplayExtent_.x;
        desc.height = requestedDisplayExtent_.y;
        desc.colors.emplace_back();
        desc.colors.front().sampler.addressMode = SamplerAddressMode::ClampToEdge;
        candidate = std::make_unique<RenderTarget>(renderContext_, desc);
        if (!candidate->isValid()) return SsaaFallback::Allocation;
    }
    if (!synchronizeTargets(ssaaFactor(scale))) return SsaaFallback::Allocation;
    if (candidate) ssaaTarget_ = std::move(candidate);
    appliedSsaa_ = scale;
    return SsaaFallback::None;
}

bool Renderer::updateResolution(RenderFrameOptions& options, RenderedFrame& frame) {
    frame.requestedSsaa = options.ssaa.scale;
    frame.ssaaFilter = options.ssaa.filter;
    // 仅改动本帧渲染副本。即使退至 1 倍，超采样请求存续期间也不叠加其他重建。
    const auto spatialOnly = [&] {
        options.renderScale = 1.f;
        options.dynamicResolution.enabled = false;
        options.upscaler = UpscalerMode::Spatial;
        options.useHaltonJitter = options.exportTemporalResolve = false;
        options.temporalDebug = TemporalDebugView::Off;
        options.jitterPixels = {};
    };
    if (frame.requestedSsaa != SsaaScale::Off) spatialOnly();
    dynamicResolution_.configure(options, requestedDisplayExtent_);
    for (auto scale = frame.requestedSsaa; scale != SsaaScale::Off;
         scale = scale == SsaaScale::Double ? SsaaScale::OneAndHalf : SsaaScale::Off) {
        const auto result = prepareSsaa(scale, options.ssaa.budgetBytes, frame);
        if (result == SsaaFallback::None) {
            frame.appliedSsaa = scale;
            return true;
        }
        frame.ssaaFallback = result;
        if (result == SsaaFallback::Backend || result == SsaaFallback::Shader) break;
    }
    if (options.dynamicResolution.enabled && gpuTimer_) {
        while (const auto sample = gpuTimer_->poll()) dynamicResolution_.observe(sample->tag, sample->milliseconds);
    }
    bool targetsReady = synchronizeTargets(dynamicResolution_.targetScale());
    if (!targetsReady && appliedSsaa_ != SsaaScale::Off) {
        // 退出 SSAA 时较低的原偏好也可能分配失败，先试原生尺寸，最后保留整组旧目标。
        frame.ssaaFallback = SsaaFallback::Allocation;
        spatialOnly();
        dynamicResolution_.configure(options, requestedDisplayExtent_);
        if (frame.requestedSsaa == SsaaScale::Off) targetsReady = synchronizeTargets(1.f);
        if (!targetsReady) {
            frame.appliedSsaa = appliedSsaa_;
            return false;
        }
    }
    ssaaTarget_.reset();
    appliedSsaa_ = SsaaScale::Off;
    if (targetsReady && options.dynamicResolution.enabled && !gpuTimerProbed_) {
        gpuTimer_ = renderContext_.createFrameGpuTimer();
        gpuTimerProbed_ = true;
    }
    if (!options.dynamicResolution.enabled && !gpuTimer_) gpuTimerProbed_ = false;
    return targetsReady;
}

bool Renderer::synchronizeTargets(float scale) {
    if (requestedDisplayExtent_.x <= 0 || requestedDisplayExtent_.y <= 0) return false;
    const auto scaledAxis = [scale](int pixels) {
        if (scale > 1.f) return int(std::ceil(pixels * double(scale)));
        return (std::max)(1, int(std::round(pixels * double(scale))));
    };
    const glm::ivec2 sceneExtent{scaledAxis(requestedDisplayExtent_.x), scaledAxis(requestedDisplayExtent_.y)};
    const bool sizeChanged = meshRenderer_->targetExtent() != sceneExtent || displayExtent_ != requestedDisplayExtent_;
    if (!sizeChanged && meshRenderer_->hasValidTarget()) {
        appliedRenderScale_ = scale;
        return true;
    }

    frameGraph_.clear();
    if (!meshRenderer_->resize(sceneExtent.x, sceneExtent.y)) {
        Logger::Error("Renderer resize failed. Keeping the previous scene and display extents.");
        return false;
    }

    appliedRenderScale_ = scale;
    displayExtent_ = requestedDisplayExtent_;
    for (auto& slot : viewHistories_) {
        slot.second.scenePoses.clear();
        slot.second.gpu = {};
        slot.second.phases = {};
        slot.second.feedback = {};
        slot.second.status = ViewHistoryStatus::TargetChanged;
    }
    lastMotionView_.reset();
    if (sizeChanged) {
        postProcessRenderer_->releaseMotionTargets();
        renderTargetPool_.clear();
    }
    renderContext_.windowsWidth = displayExtent_.x;
    renderContext_.windowsHeight = displayExtent_.y;
    Logger::Info("Renderer targets ready. scene=" + std::to_string(sceneExtent.x) + "x" +
        std::to_string(sceneExtent.y) + ", display=" + std::to_string(displayExtent_.x) + "x" +
        std::to_string(displayExtent_.y));
    return true;
}

const RenderStats& Renderer::getRenderStats() const {
    return meshRenderer_->getRenderStats();
}

std::optional<ClusterLightMetrics> Renderer::readLastClusterLightMetrics() {
    const auto grid = lastClusterLights_.lock();
    if (!grid || !grid->metricsReady || (grid->metricsSubmission && !grid->metricsSubmission->submitted)) return {};
    ClusterLightMetrics metrics;
    if (!renderContext_.readBuffer(*grid->metrics.native, grid->metrics.range(), &metrics)) return {};
    return metrics;
}

std::optional<ScreenSpaceReflectionMetrics> Renderer::readLastScreenSpaceReflectionMetrics() {
    const auto measurement = lastReflectionMeasurement_.lock();
    return measurement ? readScreenSpaceReflectionMeasurement(renderContext_, *measurement) : std::nullopt;
}

UpscalerAvailability Renderer::upscalerAvailability(UpscalerMode mode) const {
    if (!isExternalUpscaler(mode)) return UpscalerAvailability::Available;
    return renderContext_.externalUpscalerAvailability(externalKind(mode));
}

void Renderer::releaseViewHistory(RenderViewId viewId) {
    const auto exposure = viewExposures_.find(viewId.slot);
    if (exposure != viewExposures_.end() && exposure->second.viewId == viewId) viewExposures_.erase(exposure);
    const auto profile = fogProfiles_.find(viewId.slot);
    if (profile != fogProfiles_.end() && profile->second->viewId() == viewId) fogProfiles_.erase(profile);
    const auto history = viewHistories_.find(viewId.slot);
    if (history != viewHistories_.end() && history->second.viewId == viewId) viewHistories_.erase(history);
    if (lastMotionView_ && *lastMotionView_ == viewId) lastMotionView_.reset();
}

NAMESPACE_END
