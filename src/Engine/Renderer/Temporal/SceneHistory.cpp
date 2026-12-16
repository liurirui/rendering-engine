#include "SceneHistory.h"
#include <Assets/ShaderLibrary.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/FullscreenQuad.h>
#include <Renderer/RenderQueue.h>
#include <cmath>
#include <RHI/Shader.h>

NAMESPACE_START

TemporalUvBounds transparentHistoryBounds(const RenderQueue& queue, const glm::mat4& stableViewProjection, glm::ivec2 extent) {
    TemporalUvBounds result;
    const glm::vec2 margin = 1.f / glm::vec2(extent);
    for (const auto& item : queue.transparentItems) {
        const auto& box = item.worldBounds;
        if (!box.isValid()) return {glm::vec2(0.f), glm::vec2(1.f)};
        for (int corner = 0; corner < 8; ++corner) {
            const glm::vec3 world(corner & 1 ? box.max.x : box.min.x, corner & 2 ? box.max.y : box.min.y,
                corner & 4 ? box.max.z : box.min.z);
            const auto clip = stableViewProjection * glm::vec4(world, 1.f);
            // 包围盒穿过眼平面时，透视除法不能给出可靠的有限屏幕边界。
            if (!(clip.w > 0.f)) return {glm::vec2(0.f), glm::vec2(1.f)};
            const auto uv = .5f + .5f * glm::vec2(clip) / clip.w;
            if (!std::isfinite(uv.x) || !std::isfinite(uv.y)) return {glm::vec2(0.f), glm::vec2(1.f)};
            result.minUV = glm::min(result.minUV, uv - margin);
            result.maxUV = glm::max(result.maxUV, uv + margin);
        }
    }
    return result;
}

template<typename BindInputs>
static RenderGraphPassResult drawHistoryPass(RenderContext& context, RenderTarget& target, Shader& shader,
    Geometry& quad, const char* label, BindInputs bindInputs) {
    if (!context.beginRendering(target.framebuffer())) return RenderGraphPassResult::Skipped;
    const bool drawn = runRenderCommand(label, [&] {
        DepthStencilState state;
        state.depthTest = state.depthWrite = false;
        context.setDepthStencilState(state);
        GraphicsPipeline pipeline;
        pipeline.shader = &shader;
        pipeline.rasterizationState.cullMode = CullMode::None;
        context.bindPipeline(pipeline);
        bindInputs();
        context.draw(quad, 0, 6);
    });
    const bool ended = runRenderCommand(label, [&] { context.endRendering(); });
    return context.checkErrors(label) && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
}

RenderTarget* SceneHistoryTargets::acquireWriteTarget(RenderContext& context, glm::ivec2 extent, bool withFeedback) {
    auto& writeTarget = targets[writeIndex];
    if (!writeTarget) {
        RenderTargetDesc desc;
        desc.debugName = withFeedback ? "temporal/resolve" : "temporal/scene-history";
        desc.width = extent.x;
        desc.height = extent.y;
        auto& attachment = desc.colors.emplace_back();
        attachment.format = TextureFormat::RGBA32_Float;
        attachment.sampler.addressMode = SamplerAddressMode::ClampToEdge;
        if (withFeedback) {
            auto& state = desc.colors.emplace_back();
            state.format = TextureFormat::RGBA16_Float;
            state.sampler.addressMode = SamplerAddressMode::ClampToEdge;
            state.sampler.minFilter = state.sampler.magFilter = TexelFilter::Nearest;
        }
        auto target = std::make_unique<RenderTarget>(context, desc);
        if (!target->isValid()) return nullptr;
        writeTarget = std::move(target);
    }
    return writeTarget.get();
}

RenderGraphResourceHandle SceneHistoryCapture::addPass(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
    SceneHistoryTargets& history, const UpscaleFrameInput& frame, glm::ivec2 extent, const glm::mat4& projection) {
    auto shader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::SceneHistoryShaderName()), ShaderPassType::Forward);
    if (!shader) return {};
    if (!quad_) quad_ = createFullscreenQuad(context);
    if (!quad_) return {};
    auto* writeTarget = history.acquireWriteTarget(context, extent, false);
    if (!writeTarget) return {};
    const auto output = graph.importTexture("temporal scene history", *writeTarget->colorTexture());
    graph.addPass("temporal scene history", {{frame.hdr, TextureAccess::ShaderSample}, {frame.depth, TextureAccess::ShaderSample},
        {output, TextureAccess::ColorAttachment}}, [shader, color = frame.hdr, depth = frame.depth, target = writeTarget,
            geometry = quad_.get(), jitterUV = frame.jitterUV, inverseProjection = glm::inverse(projection)]
            (RenderContext* context, const RenderGraphPassInputs& inputs) {
        return drawHistoryPass(*context, *target, *shader, *geometry, "scene history capture", [&] {
            shader->setVec2("jitterUV", jitterUV.x, jitterUV.y);
            shader->setMat4("inverseProjection", inverseProjection);
            shader->setInt("sceneColor", 0);
            shader->setInt("sceneDepth", 1);
            context->bindTexture2D(0, inputs.sampledTexture(color));
            context->bindTexture2D(1, inputs.sampledTexture(depth));
        });
    });
    return output;
}

static RenderGraphFramebufferViews createHistoryOutput(RenderGraph& graph, const char* name, glm::ivec2 extent) {
    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = extent.x;
    desc.height = extent.y;
    auto& attachment = desc.colors.emplace_back();
    attachment.format = TextureFormat::RGBA32_Float;
    attachment.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    return graph.createTransientFramebuffer(name, desc);
}

RenderGraphResourceHandle SceneHistoryCapture::addVisibleTransparency(RenderGraph& graph, RenderContext& context,
    ShaderLibrary& shaders, SceneHistoryTargets& feedback, RenderGraphResourceHandle emissiveMask,
    glm::ivec2 extent, glm::vec2 jitterUV) {
    if (!quad_ || !emissiveMask.isValid()) return {};
    const auto shader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::ExternalReactiveMaskShaderName()),
        ShaderPassType::Forward, {"ENGINE_VISIBLE_TRANSPARENCY"});
    if (!shader) return {};
    auto& target = feedback.coverage[feedback.writeIndex];
    if (!target || target->width() != extent.x || target->height() != extent.y) {
        RenderTargetDesc desc;
        desc.debugName = "temporal/visible-transparency";
        desc.width = extent.x;
        desc.height = extent.y;
        auto& color = desc.colors.emplace_back();
        color.format = TextureFormat::R8_UNorm;
        color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
        auto candidate = std::make_unique<RenderTarget>(context, desc);
        if (!candidate->isValid()) return {};
        target = std::move(candidate);
    }
    const auto mask = graph.importTexture("visible transparency", *target->colorTexture());
    graph.addPass("visible transparency", {{emissiveMask, TextureAccess::ShaderSample}, {mask, TextureAccess::ColorAttachment}},
        [shader, emissiveMask, jitterUV, output = target.get(), quad = quad_.get()]
        (RenderContext* ctx, const RenderGraphPassInputs& inputs) {
            return drawHistoryPass(*ctx, *output, *shader, *quad, "visible transparency", [&] {
                shader->setVec2("jitterUV", jitterUV);
                shader->setInt("emissiveCoverage", 0);
                ctx->bindTexture2D(0, inputs.sampledTexture(emissiveMask));
            });
        });
    return mask;
}

RenderGraphResourceHandle SceneHistoryCapture::addExternalReactiveMask(RenderGraph& graph, RenderContext& context,
    ShaderLibrary& shaders, const UpscaleFrameInput& frame, ReactiveMaskGrid grid) {
    if (grid == ReactiveMaskGrid::None) return {};
    const auto shader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::ExternalReactiveMaskShaderName()), ShaderPassType::Forward);
    if (!shader) return {};
    if (!quad_) quad_ = createFullscreenQuad(context);
    if (!quad_) return {};

    RenderTargetDesc desc;
    desc.debugName = "temporal/external-reactive-mask";
    desc.width = frame.sceneExtent.x;
    desc.height = frame.sceneExtent.y;
    auto& color = desc.colors.emplace_back();
    color.format = TextureFormat::R8_UNorm;
    color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    color.sampler.minFilter = color.sampler.magFilter = TexelFilter::Nearest;
    const auto target = graph.createTransientFramebuffer("external reactive mask", desc);
    const auto output = target.colors.front();
    const glm::vec2 offset = grid == ReactiveMaskGrid::RasterScene ? frame.jitterUV : glm::vec2(0.f);
    graph.addPass("external reactive mask", {{output, TextureAccess::ColorAttachment}},
        [&graph, shader, framebuffer = target.framebuffer, geometry = quad_.get(), bounds = frame.reactiveCoverage, offset]
        (RenderContext* renderContext, const RenderGraphPassInputs&) {
            const auto label = "external reactive mask";
            auto* renderTarget = graph.framebufferTarget(framebuffer);
            if (!renderTarget) return RenderGraphPassResult::Skipped;
            return drawHistoryPass(*renderContext, *renderTarget, *shader, *geometry, label, [&] {
                shader->setVec2("reactiveMin", bounds.minUV + offset);
                shader->setVec2("reactiveMax", bounds.maxUV + offset);
            });
        });
    return output;
}

RenderGraphResourceHandle SceneHistoryCapture::addForegroundMotion(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
    RenderGraphResourceHandle depth, RenderGraphResourceHandle velocity, RenderGraphResourceHandle validity,
    glm::ivec2 extent, const glm::mat4& projection) {
    auto shader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::ForegroundMotionShaderName()), ShaderPassType::Forward);
    if (!shader || !depth.isValid()) return {};
    if (!quad_) quad_ = createFullscreenQuad(context);
    if (!quad_) return {};
    const auto output = createHistoryOutput(graph, "temporal/foreground-motion", extent);
    graph.addPass("foreground motion", {{depth, TextureAccess::ShaderSample}, {velocity, TextureAccess::ShaderSample},
        {validity, TextureAccess::ShaderSample}, {output.colors.front(), TextureAccess::ColorAttachment}},
        [this, &graph, framebuffer = output.framebuffer, shader, depth, velocity, validity, projection]
        (RenderContext* ctx, const RenderGraphPassInputs& inputs) {
            auto* target = graph.framebufferTarget(framebuffer);
            if (!target) return RenderGraphPassResult::Skipped;
            return drawHistoryPass(*ctx, *target, *shader, *quad_, "foreground motion", [&] {
                shader->setVec2("projectionZ", projection[2][2], projection[3][2]);
                shader->setInt("sceneDepth", 0);
                shader->setInt("velocity", 1);
                shader->setInt("validityDepth", 2);
                ctx->bindTexture2D(0, inputs.sampledTexture(depth));
                ctx->bindTexture2D(1, inputs.sampledTexture(velocity));
                ctx->bindTexture2D(2, inputs.sampledTexture(validity));
            });
        });
    return output.colors.front();
}

ReprojectionExports SceneHistoryCapture::addReprojection(RenderGraph& graph, ShaderLibrary& shaders,
    const Texture2D& previous, RenderGraphResourceHandle current, RenderGraphResourceHandle velocity,
    RenderGraphResourceHandle validity, glm::vec2 jitterUV, bool hasPreviousDepth, bool clipColors, bool useForegroundMotion) {
    ShaderHandle handle(ShaderLibrary::HistoryReprojectionShaderName());
    if (useForegroundMotion) handle.defines.emplace_back("ENGINE_FOREGROUND_MOTION");
    auto shader = shaders.getPassStrict(handle, ShaderPassType::Forward);
    if (!shader || !quad_) return {};
    const glm::ivec2 extent(previous.width(), previous.height());
    const auto output = createHistoryOutput(graph, "temporal/reprojection", extent);
    const auto past = graph.importInitializedTexture("previous stable scene history", previous);
    graph.addPass("history reprojection", {{current, TextureAccess::ShaderSample}, {past, TextureAccess::ShaderSample},
        {velocity, TextureAccess::ShaderSample}, {validity, TextureAccess::ShaderSample}, {output.colors.front(), TextureAccess::ColorAttachment}},
        [this, &graph, framebuffer = output.framebuffer, shader, current, past, velocity, validity, jitterUV]
        (RenderContext* context, const RenderGraphPassInputs& inputs) {
            auto* target = graph.framebufferTarget(framebuffer);
            if (!target) return RenderGraphPassResult::Skipped;
            return drawHistoryPass(*context, *target, *shader, *quad_, "history reprojection", [&] {
                shader->setVec2("jitterUV", jitterUV.x, jitterUV.y);
                shader->setInt("currentHistory", 0);
                shader->setInt("previousHistory", 1);
                shader->setInt("velocity", 2);
                shader->setInt("validity", 3);
                context->bindTexture2D(0, inputs.sampledTexture(current));
                context->bindTexture2D(1, inputs.sampledTexture(past));
                context->bindTexture2D(2, inputs.sampledTexture(velocity));
                context->bindTexture2D(3, inputs.sampledTexture(validity));
            });
        });
    const auto raw = output.colors.front();
    ReprojectionExports exports{graph.exportTexture("reprojected scene history", {raw})};
    exports.rawInput = raw;
    exports.previousInput = past;
    if (!hasPreviousDepth) return exports;
    const auto validated = addFilter(graph, shaders, Filter::DepthTest, raw, useForegroundMotion ? velocity : validity,
        extent, jitterUV, useForegroundMotion);
    if (!validated.isValid()) return exports;
    exports.depthValidated = graph.exportTexture("depth validated scene history", {validated});
    exports.validatedInput = validated;
    if (clipColors) {
        const auto clipped = addFilter(graph, shaders, Filter::ColorClip, validated, current, extent, jitterUV);
        if (clipped.isValid()) {
            exports.clippedInput = clipped;
            exports.colorClipped = graph.exportTexture("color clipped scene history", {clipped});
        }
    }
    return exports;
}

RenderGraphResourceHandle SceneHistoryCapture::addFilter(RenderGraph& graph, ShaderLibrary& shaders, Filter filter,
    RenderGraphResourceHandle history, RenderGraphResourceHandle reference, glm::ivec2 extent, glm::vec2 jitterUV, bool useForegroundMotion) {
    const bool depthTest = filter == Filter::DepthTest;
    const char* name = depthTest ? "temporal/depth-test" : "temporal/color-clip";
    ShaderHandle handle(depthTest ? ShaderLibrary::HistoryDepthTestShaderName() : ShaderLibrary::HistoryColorClipShaderName());
    if (useForegroundMotion) handle.defines.emplace_back("ENGINE_FOREGROUND_MOTION");
    auto shader = shaders.getPassStrict(handle, ShaderPassType::Forward);
    if (!shader) return {};
    const auto output = createHistoryOutput(graph, name, extent);
    graph.addPass(name, {{history, TextureAccess::ShaderSample}, {reference, TextureAccess::ShaderSample},
        {output.colors.front(), TextureAccess::ColorAttachment}}, [this, &graph, framebuffer = output.framebuffer, shader,
            name, depthTest, history, reference, jitterUV](RenderContext* context, const RenderGraphPassInputs& inputs) {
            auto* target = graph.framebufferTarget(framebuffer);
            if (!target) return RenderGraphPassResult::Skipped;
            return drawHistoryPass(*context, *target, *shader, *quad_, name, [&] {
                if (depthTest) shader->setVec2("jitterUV", jitterUV.x, jitterUV.y);
                shader->setInt(depthTest ? "reprojectedHistory" : "validatedHistory", 0);
                shader->setInt(depthTest ? "validityDepth" : "currentHistory", 1);
                context->bindTexture2D(0, inputs.sampledTexture(history));
                context->bindTexture2D(1, inputs.sampledTexture(reference));
            });
        });
    return output.colors.front();
}

TemporalResolveExports SceneHistoryCapture::addResolve(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
    SceneHistoryTargets& targets, RenderGraphResourceHandle current, RenderGraphResourceHandle clipped, RenderGraphResourceHandle velocity,
    const RenderTarget* previous, glm::ivec2 extent, const UpscaleFrameInput& frame, std::optional<TemporalReactiveInputs> reactive) {
    if (frame.resetHistory) previous = nullptr;
    else if (!previous || !clipped.isValid() || !velocity.isValid()) return {};
    ShaderHandle handle(ShaderLibrary::TemporalResolveShaderName());
    if (previous) handle.defines.emplace_back("ENGINE_USE_HISTORY");
    if (previous && reactive) handle.defines.emplace_back("ENGINE_REACTIVE_HISTORY");
    const bool stationary = previous && reactive && reactive->stationaryHistory.isValid();
    if (stationary) handle.defines.emplace_back("ENGINE_STATIC_COVERAGE");
    auto shader = shaders.getPassStrict(handle, ShaderPassType::Forward);
    if (!shader) return {};
    auto* target = targets.acquireWriteTarget(context, extent, true);
    if (!target) return {};
    const auto color = graph.importTexture("resolved stable scene", *target->colorTexture());
    const auto state = graph.importTexture("temporal feedback", *target->colorTexture(1));
    std::vector<RenderGraphResourceAccess> accesses{{current, TextureAccess::ShaderSample},
        {color, TextureAccess::ColorAttachment}, {state, TextureAccess::ColorAttachment}};
    RenderGraphResourceHandle priorState;
    // 首帧也需要生成当前遮罩，供下一次成功反馈使用。
    if (reactive && reactive->currentMask.isValid())
        accesses.push_back(RenderGraphResourceAccess::sampleIfWritten(reactive->currentMask));
    if (previous) {
        if (reactive && reactive->previousMask.isValid())
            accesses.push_back(RenderGraphResourceAccess::sampleIfAvailable(reactive->previousMask));
        priorState = graph.importInitializedTexture("previous feedback state", *previous->colorTexture(1));
        for (auto input : {clipped, velocity, priorState}) accesses.emplace_back(input, TextureAccess::ShaderSample);
        if (reactive) accesses.emplace_back(reactive->unfiltered, TextureAccess::ShaderSample);
        if (stationary) {
            // 前景扩张会覆盖中心的速度，静止判定必须查原始速度和有效性。
            for (auto input : {reactive->stationaryHistory, frame.motion, frame.motionValidity})
                accesses.emplace_back(input, TextureAccess::ShaderSample);
        }
    }
    graph.addPass("temporal feedback", std::move(accesses), [this, target, shader, current, clipped, velocity, priorState, reactive,
        stationary, motion = frame.motion, validity = frame.motionValidity, jitterUV = frame.jitterUV]
        (RenderContext* ctx, const RenderGraphPassInputs& inputs) {
        return drawHistoryPass(*ctx, *target, *shader, *quad_, "temporal feedback", [&] {
            shader->setInt("currentHistory", 0);
            ctx->bindTexture2D(0, inputs.sampledTexture(current));
            if (priorState.isValid()) {
                shader->setVec2("jitterUV", jitterUV.x, jitterUV.y);
                shader->setInt("clippedHistory", 1);
                shader->setInt("velocity", 2);
                shader->setInt("previousFeedback", 3);
                ctx->bindTexture2D(1, inputs.sampledTexture(clipped));
                ctx->bindTexture2D(2, inputs.sampledTexture(velocity));
                ctx->bindTexture2D(3, inputs.sampledTexture(priorState));
                if (reactive) {
                    shader->setInt("unfilteredHistory", 4);
                    ctx->bindTexture2D(4, inputs.sampledTexture(reactive->unfiltered));
                    // 遮罩缺失或切换采样状态失败时退回原边界。未启用的采样器指向已绑定的二维纹理。
                    const auto bindMask = [&](RenderGraphResourceHandle mask, int slot, const char* sampler, const char* enabled) {
                        const auto* texture = inputs.sampledTexture(mask);
                        const bool bound = texture && ctx->bindPassTexture2D(slot, *texture);
                        shader->setInt(sampler, bound ? slot : 0);
                        shader->setBool(enabled, bound);
                    };
                    bindMask(reactive->currentMask, 5, "currentCoverage", "useCurrentCoverage");
                    bindMask(reactive->previousMask, 6, "previousCoverage", "usePreviousCoverage");
                    if (stationary) {
                        shader->setInt("stationaryHistory", 7);
                        shader->setInt("surfaceMotion", 8);
                        shader->setInt("surfaceValidity", 9);
                        ctx->bindTexture2D(7, inputs.sampledTexture(reactive->stationaryHistory));
                        ctx->bindTexture2D(8, inputs.sampledTexture(motion));
                        ctx->bindTexture2D(9, inputs.sampledTexture(validity));
                    }
                    shader->setVec2("reactiveMin", reactive->current.minUV);
                    shader->setVec2("reactiveMax", reactive->current.maxUV);
                    shader->setVec2("previousReactiveMin", reactive->previous.minUV);
                    shader->setVec2("previousReactiveMax", reactive->previous.maxUV);
                }
            }
        });
    });
    return {graph.exportTexture("resolved temporal history", {color}), graph.exportTexture("temporal feedback state", {state}), color, state};
}

UpscaleOutput SceneHistoryCapture::addSceneColor(RenderGraph& graph, ShaderLibrary& shaders, RenderGraphResourceHandle resolved,
    const UpscaleFrameInput& frame, glm::ivec2 extent, bool sharpen) {
    auto shader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::TemporalSceneColorShaderName()), ShaderPassType::Forward);
    if (!shader) return {};
    const auto output = createHistoryOutput(graph, "temporal/scene-color", extent);
    graph.addPass("temporal scene color", {{resolved, TextureAccess::ShaderSample}, {frame.hdr, TextureAccess::ShaderSample},
        {output.colors.front(), TextureAccess::ColorAttachment}}, [this, &graph, framebuffer = output.framebuffer, shader,
        resolved, scene = frame.hdr, jitterUV = frame.jitterUV, sharpen](RenderContext* ctx, const RenderGraphPassInputs& inputs) {
            auto* target = graph.framebufferTarget(framebuffer);
            if (!target) return RenderGraphPassResult::Skipped;
            return drawHistoryPass(*ctx, *target, *shader, *quad_, "temporal scene color", [&] {
                shader->setVec2("jitterUV", jitterUV.x, jitterUV.y);
                shader->setBool("sharpen", sharpen);
                shader->setInt("resolved", 0);
                shader->setInt("scene", 1);
                ctx->bindTexture2D(0, inputs.sampledTexture(resolved));
                ctx->bindTexture2D(1, inputs.sampledTexture(scene));
            });
        });
    return {output.colors.front(), extent};
}

NAMESPACE_END
