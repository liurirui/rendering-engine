#include "ViewExposure.h"

#include <Assets/ShaderLibrary.h>
#include <Renderer/FullscreenQuad.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RenderFrameOptions.h>
#include <RHI/Shader.h>
#include <cmath>

NAMESPACE_START

ViewExposure::ViewExposure(RenderContext& context, ShaderLibrary& shaders)
    : context_(context), shaders_(shaders), meter_(context, shaders) {}

bool ViewExposure::prepareTargets() {
    if (targets_[0] && targets_[1]) return true;
    RenderTargetDesc desc;
    desc.width = desc.height = 1;
    RenderTargetColorDesc color;
    color.format = TextureFormat::RGBA32_Float;
    desc.colors.push_back(color);
    std::array<std::unique_ptr<RenderTarget>, 2> candidates;
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        desc.debugName = "display/exposure-state-" + std::to_string(index);
        auto target = std::make_unique<RenderTarget>(context_, desc);
        if (!target->isValid()) return false;
        candidates[index] = std::move(target);
    }
    targets_ = std::move(candidates);
    return true;
}

ExposureFrameOutput ViewExposure::schedule(RenderGraph& graph, RenderGraphResourceHandle hdr,
    const AutoExposureOptions& options, float timeSeconds, bool continuous, float manualExposure) {
    const auto shader = shaders_.getPassStrict(ShaderHandle(ShaderLibrary::ExposureAdaptShaderName()), ShaderPassType::Forward);
    if (!shader || !prepareTargets()) return {};
    if (!quad_) quad_ = createFullscreenQuad(context_);
    if (!quad_) return {};

    const auto measurement = meter_.schedule(graph, hdr, {LuminanceHistogramInput::Sampled, options.includedPercentiles});
    if (!measurement.measurement.isValid()) return {};
    auto& target = *targets_[writeSlot_];
    const auto output = graph.importTexture("exposure adapted state", *target.colorTexture());
    RenderGraphResourceHandle previous;
    using Access = RenderGraphResourceAccess;
    std::vector<Access> uses{Access::sampleIfWritten(measurement.measurement), {output, TextureAccess::ColorAttachment}};
    const float elapsed = timeSeconds - previousTime_;
    if (continuous && validHistory_ && std::isfinite(elapsed) && elapsed >= 0.f) {
        const auto* previousState = targets_[1 - writeSlot_]->colorTexture();
        previous = graph.importInitializedTexture("previous view exposure", *previousState);
        uses.push_back(Access::sampleIfAvailable(previous));
    }

    const AutoExposureOptions defaults;
    auto evLimits = options.exposureEv;
    if (!(evLimits.x >= -24.f && evLimits.x <= evLimits.y && evLimits.y <= 24.f)) evLimits = defaults.exposureEv;
    const auto timeConstant = [](float value, float fallback) {
        return std::isfinite(value) && value >= 0.f ? value : fallback;
    };
    const glm::vec2 adaptation(timeConstant(options.brightenSeconds, defaults.brightenSeconds),
        timeConstant(options.darkenSeconds, defaults.darkenSeconds));
    constexpr auto pass = "display/adapt-exposure";
    graph.addPass(pass, std::move(uses),
        [this, &target, shader, source = measurement.measurement, previous, evLimits, adaptation, elapsed, manualExposure, pass]
        (RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            const auto* current = inputs.sampledTexture(source);
            if (!current || !rhi->beginRendering(target.framebuffer())) return RenderGraphPassResult::Skipped;
            const auto* history = inputs.sampledTexture(previous);
            const bool currentBound = rhi->bindPassTexture2D(0, *current);
            const bool historyBound = currentBound && rhi->bindPassTexture2D(1, history ? *history : *current);
            const bool drawn = historyBound && runRenderCommand(pass, [&] {
                GraphicsPipeline pipeline;
                pipeline.shader = shader.get();
                pipeline.rasterizationState.cullMode = CullMode::None;
                rhi->setDepthStencilState({false, false});
                rhi->bindPipeline(pipeline);
                shader->setInt("measurement", 0);
                shader->setInt("previousExposure", 1);
                shader->setBool("hasPrevious", history != nullptr);
                shader->setVec2("evLimits", evLimits.x, evLimits.y);
                shader->setVec2("adaptationSeconds", adaptation.x, adaptation.y);
                shader->setFloat("elapsed", history ? elapsed : 0.f);
                shader->setFloat("manualExposure", manualExposure);
                rhi->draw(*quad_, 0, 6);
            });
            if (historyBound) rhi->restorePassTexture2D(1);
            if (currentBound) rhi->restorePassTexture2D(0);
            const bool ended = runRenderCommand(pass, [&] { rhi->endRendering(); });
            if (!rhi->checkErrors(pass) || !ended) return RenderGraphPassResult::Failed;
            return drawn ? RenderGraphPassResult::Success : RenderGraphPassResult::Skipped;
        });
    return {output, measurement.path};
}

void ViewExposure::finish(const RenderGraph& graph, const ExposureFrameOutput& output, float timeSeconds) {
    validHistory_ = output.state.isValid() && graph.wasWritten(output.state);
    if (!validHistory_) return;
    previousTime_ = timeSeconds;
    writeSlot_ = 1 - writeSlot_;
}

NAMESPACE_END
