#include "SceneHistory.h"
#include <Assets/MaterialSchema.h>
#include <Assets/ShaderLibrary.h>
#include <Base/Camera.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/FullscreenQuad.h>
#include <Renderer/RenderQueue.h>
#include <cmath>
#include <limits>
#include <RHI/Shader.h>

NAMESPACE_START

TemporalUvBounds transparentHistoryBounds(const RenderQueue& queue, const glm::mat4& stableViewProjection, glm::ivec2 extent) {
    TemporalUvBounds result;
    const glm::vec2 margin = 1.f / glm::vec2(extent);
    for (const auto index : queue.transparentOrder) {
        const auto& item = queue.items[index];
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

void ReprojectionExports::retainForInspection(RenderGraph& graph) {
    if (rawInput.isValid()) raw = graph.exportTexture("reprojected scene history", {rawInput});
    if (validatedInput.isValid()) depthValidated = graph.exportTexture("depth validated scene history", {validatedInput});
    if (clippedInput.isValid()) colorClipped = graph.exportTexture("color clipped scene history", {clippedInput});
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
    ReprojectionExports exports;
    exports.rawInput = raw;
    exports.previousInput = past;
    if (!hasPreviousDepth) return exports;
    const auto validated = addFilter(graph, shaders, Filter::DepthTest, raw, useForegroundMotion ? velocity : validity,
        extent, jitterUV, useForegroundMotion);
    if (!validated.isValid()) return exports;
    exports.validatedInput = validated;
    if (clipColors) {
        const auto clipped = addFilter(graph, shaders, Filter::ColorClip, validated, current, extent, jitterUV);
        if (clipped.isValid()) {
            exports.clippedInput = clipped;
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

// 透明面没有独立速度，不能拿水底的速度代替。用相机到包围盒的最短距离，
// 把视锥内任一点的前后裁剪坐标差换算成保守的屏幕位移上界。
// 在视锥内，沿任意世界轴前进的距离都受视深和视锥斜率限制。
// 大面积湖泊可能延伸到相机正下方，包围盒最近点却在屏幕外，不能用它估计可见水面速度。
static float minimumVisibleDepth(const CameraView& view, const Bounds& box) {
    if (!box.isValid()) return 0.f;
    const auto distance = glm::abs(view.position - glm::clamp(view.position, box.min, box.max));
    const glm::mat3 toWorld = glm::transpose(glm::mat3(view.view));
    const auto reach = glm::abs(toWorld[0]) / view.projection[0][0] +
        glm::abs(toWorld[1]) / view.projection[1][1] + glm::abs(toWorld[2]);
    const auto depth = distance / reach;
    return (std::max)({depth.x, depth.y, depth.z});
}

static float projectedDrift(const CameraView& view, const CameraView& previous, glm::ivec2 extent, float distance) {
    if (view.view == previous.view && view.projection == previous.projection) return 0.f;
    if (!(distance > 0.f)) return std::numeric_limits<float>::infinity();
    const glm::dmat4 projection(view.projection);
    const auto delta = glm::dmat4(previous.projection) * glm::dmat4(previous.view) *
        glm::inverse(glm::dmat4(view.view)) - projection;
    // 用当前视深归一化视空间坐标，得到 (x/z, y/z, -1, 1/z) 各分量的绝对值上界。
    const glm::dvec2 slopes = 1.0 / glm::dvec2(projection[0][0], projection[1][1]);
    const double inverseZ = 1.0 / distance;
    const glm::dvec4 error = glm::abs(delta[0]) * slopes.x + glm::abs(delta[1]) * slopes.y +
        glm::abs(delta[2]) + glm::abs(delta[3]) * inverseZ;
    if (error.w >= 1.0) return std::numeric_limits<float>::infinity();
    const glm::dvec2 pixels = 0.5 * glm::dvec2(extent) * (glm::dvec2(error) + error.w) / (1.0 - error.w);
    return static_cast<float>(glm::length(pixels));
}

float TemporalPhaseWindow::updateTransparency(const RenderQueue& queue, const CameraView& view,
    const CameraView& previous, glm::ivec2 extent) {
    const auto items = queue.transparentItems();
    bool stable = items.size() == transparentMaterials.size();
    float nearest = Camera::farPlane;
    transparentMaterials.resize(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        auto& last = transparentMaterials[i];
        // 有前姿态才说明实例、网格及绘制范围连续。变形物体不能只用刚体矩阵证明静止。
        stable = stable && item.previousWorldMatrix && *item.previousWorldMatrix == item.worldMatrix &&
            !item.deformation && item.material && last;
        if (stable) {
            nearest = (std::min)(nearest, minimumVisibleDepth(view, item.worldBounds));
            for (const auto& parameter : materialSchema()) {
                const auto value = parameter.read(*item.material);
                // 可写贴图可能原地更新，引用相同不能证明内容相同。
                const auto* texture = std::get_if<MaterialTexture>(&value);
                const auto writable = TextureUsage::ColorAttachment | TextureUsage::DepthStencilAttachment |
                    TextureUsage::Storage | TextureUsage::ResolveDestination | TextureUsage::TransferDestination;
                if ((texture && *texture && hasUsage((*texture)->desc().usage, writable)) ||
                    !sameMaterialValue(parameter.read(*last), value)) {
                    stable = false;
                    break;
                }
            }
        }
        last = item.material;
    }
    if (!stable) return std::numeric_limits<float>::infinity();
    return items.size() == 0 ? 0.f : projectedDrift(view, previous, extent, nearest);
}

void TemporalPhaseWindow::commit(bool written) {
    if (!written) {
        count = 0;
        transparentMaterials.clear();
        return;
    }
    next = (next + 1) % capacity;
    if (count < 2 * period) ++count;
}

TemporalPhaseInputs SceneHistoryCapture::addPhase(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
    TemporalPhaseWindow& window, RenderGraphResourceHandle current, RenderGraphResourceHandle foreground,
    const UpscaleFrameInput& frame, glm::ivec2 extent, const TemporalReactiveInputs& reactive, bool stableTransparency) {
    const auto shader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::TemporalPhaseShaderName()), ShaderPassType::Forward);
    if (!shader) return {};
    auto& slot = window.samples[window.next];
    if (!slot) {
        RenderTargetDesc desc;
        desc.debugName = "temporal/phase";
        desc.width = extent.x;
        desc.height = extent.y;
        auto& sample = desc.colors.emplace_back();
        sample.format = TextureFormat::RGBA16_Float;
        sample.sampler.addressMode = SamplerAddressMode::ClampToEdge;
        sample.sampler.minFilter = sample.sampler.magFilter = TexelFilter::Nearest;
        auto target = std::make_unique<RenderTarget>(context, desc);
        if (!target->isValid()) return {};
        slot = std::move(target);
    }

    TemporalPhaseInputs result;
    result.current = graph.importTexture("current jitter phase", *slot->colorTexture());
    const auto past = [&](unsigned age) {
        const auto index = (window.next + window.capacity - age) % window.capacity;
        return graph.importInitializedTexture("past jitter phase", *window.samples[index]->colorTexture());
    };
    // 同一抖动位置相隔恰好一轮。不同位置的深度或颜色不一致，本身不能说明发生了运动。
    RenderGraphResourceHandle previous;
    std::vector<RenderGraphResourceAccess> accesses{{current, TextureAccess::ShaderSample},
        {frame.hdr, TextureAccess::ShaderSample}, {foreground, TextureAccess::ShaderSample}, {frame.motion, TextureAccess::ShaderSample},
        {frame.motionValidity, TextureAccess::ShaderSample}, {result.current, TextureAccess::ColorAttachment}};
    if (window.count >= window.period) {
        previous = past(window.period);
        accesses.emplace_back(previous, TextureAccess::ShaderSample);
    }
    if (reactive.currentMask.isValid())
        accesses.push_back(RenderGraphResourceAccess::sampleIfWritten(reactive.currentMask));
    if (reactive.previousMask.isValid())
        accesses.push_back(RenderGraphResourceAccess::sampleIfAvailable(reactive.previousMask));
    graph.addPass("temporal phase sample", std::move(accesses), [this, target = slot.get(), shader, current, previous,
        foreground, scene = frame.hdr, motion = frame.motion, validity = frame.motionValidity,
        jitterUV = frame.jitterUV, reactive, stableTransparency]
        (RenderContext* ctx, const RenderGraphPassInputs& inputs) {
        return drawHistoryPass(*ctx, *target, *shader, *quad_, "temporal phase sample", [&] {
            shader->setFloat("maxDrift", TemporalPhaseWindow::maxDrift);
            shader->setVec2("jitterUV", jitterUV.x, jitterUV.y);
            shader->setInt("currentHistory", 0);
            shader->setInt("foregroundMotion", 1);
            shader->setInt("surfaceMotion", 2);
            shader->setInt("surfaceValidity", 3);
            ctx->bindTexture2D(0, inputs.sampledTexture(current));
            ctx->bindTexture2D(1, inputs.sampledTexture(foreground));
            ctx->bindTexture2D(2, inputs.sampledTexture(motion));
            ctx->bindTexture2D(3, inputs.sampledTexture(validity));
            // 水面等大物体的投影边界可能覆盖全屏。只剔除实际可见的动态透明像素，遮罩缺失才退回边界。
            const auto rejectBounds = [&](const TemporalUvBounds& bounds, RenderGraphResourceHandle mask,
                int slot, const char* sampler, const char* enabled) {
                const auto* texture = inputs.sampledTexture(mask);
                const bool bound = texture && !stableTransparency && ctx->bindPassTexture2D(slot, *texture);
                shader->setInt(sampler, bound ? slot : 0);
                shader->setBool(enabled, bound);
                if (texture && (stableTransparency || bound)) return TemporalUvBounds{};
                return bounds;
            };
            const auto now = rejectBounds(reactive.current, reactive.currentMask, 6, "currentCoverage", "useCurrentCoverage");
            const auto old = rejectBounds(reactive.previous, reactive.previousMask, 7, "previousCoverage", "usePreviousCoverage");
            shader->setVec2("rejectMin", glm::min(now.minUV, old.minUV));
            shader->setVec2("rejectMax", glm::max(now.maxUV, old.maxUV));
            shader->setInt("rasterScene", 5);
            ctx->bindTexture2D(5, inputs.sampledTexture(scene));
            shader->setBool("hasPhase", previous.isValid());
            shader->setInt("previousPhase", previous.isValid() ? 4 : 0);
            if (previous.isValid()) ctx->bindTexture2D(4, inputs.sampledTexture(previous));
        });
    });
    // 第二轮结束时，窗口内每个样本都已与上一轮的同相位样本核对。
    // 分开求均值，让不合格的像素仍能用完整的运动重投影，且单个着色器不超过 16 个采样器。
    if (window.count + 1 < 2 * window.period) return result;
    ShaderHandle handle(ShaderLibrary::TemporalPhaseShaderName());
    handle.defines.emplace_back("ENGINE_PHASE_AVERAGE");
    const auto average = shaders.getPassStrict(handle, ShaderPassType::Forward);
    if (!average) return result;
    const auto target = createHistoryOutput(graph, "temporal/phase-average", extent);
    result.average = target.colors.front();
    std::array<RenderGraphResourceHandle, TemporalPhaseWindow::period> phases;
    std::vector<RenderGraphResourceAccess> reads{{result.average, TextureAccess::ColorAttachment}};
    for (unsigned i = 0; i < phases.size(); ++i) {
        phases[i] = i ? past(i) : result.current;
        reads.emplace_back(phases[i], TextureAccess::ShaderSample);
    }
    graph.addPass("temporal phase average", std::move(reads), [this, &graph, average, phases, framebuffer = target.framebuffer]
        (RenderContext* ctx, const RenderGraphPassInputs& inputs) {
        auto* output = graph.framebufferTarget(framebuffer);
        if (!output) return RenderGraphPassResult::Skipped;
        return drawHistoryPass(*ctx, *output, *average, *quad_, "temporal phase average", [&] {
            constexpr const char* names[] = {"phase0", "phase1", "phase2", "phase3", "phase4", "phase5", "phase6", "phase7"};
            static_assert(std::size(names) == TemporalPhaseWindow::period);
            for (unsigned i = 0; i < phases.size(); ++i) {
                average->setInt(names[i], i);
                ctx->bindTexture2D(i, inputs.sampledTexture(phases[i]));
            }
        });
    });
    return result;
}

TemporalResolveExports SceneHistoryCapture::addResolve(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
    SceneHistoryTargets& targets, RenderGraphResourceHandle current, RenderGraphResourceHandle clipped, RenderGraphResourceHandle velocity,
    const RenderTarget* previous, glm::ivec2 extent, const UpscaleFrameInput& frame, std::optional<TemporalReactiveInputs> reactive) {
    if (frame.resetHistory) previous = nullptr;
    else if (!previous || !clipped.isValid() || !velocity.isValid()) return {};
    ShaderHandle handle(ShaderLibrary::TemporalResolveShaderName());
    if (previous) handle.defines.emplace_back("ENGINE_USE_HISTORY");
    if (previous && reactive) handle.defines.emplace_back("ENGINE_REACTIVE_HISTORY");
    const bool coverage = previous && reactive && reactive->coverageHistory.isValid();
    if (coverage) handle.defines.emplace_back(reactive->stationaryCamera ? "ENGINE_STATIC_COVERAGE" : "ENGINE_MOVING_COVERAGE");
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
        if (reactive && reactive->phases.current.isValid())
            accesses.push_back(RenderGraphResourceAccess::sampleIfWritten(reactive->phases.current));
        if (coverage) {
            if (reactive->phases.average.isValid())
                accesses.push_back(RenderGraphResourceAccess::sampleIfWritten(reactive->phases.average));
            // 扩张速度只代表前景，轮廓两侧还要分别验证原始速度。
            for (auto input : {reactive->coverageHistory, frame.motion, frame.motionValidity})
                accesses.emplace_back(input, TextureAccess::ShaderSample);
        }
    }
    graph.addPass("temporal feedback", std::move(accesses), [this, target, shader, current, clipped, velocity, priorState, reactive,
        coverage, motion = frame.motion, validity = frame.motionValidity, jitterUV = frame.jitterUV]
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
                        return !mask.isValid() || bound;
                    };
                    const bool currentMaskReady = bindMask(reactive->currentMask, 5, "currentCoverage", "useCurrentCoverage");
                    const bool previousMaskReady = bindMask(reactive->previousMask, 6, "previousCoverage", "usePreviousCoverage");
                    if (coverage) {
                        if (!reactive->stationaryCamera) shader->setBool("slowTransparency", reactive->slowTransparency);
                        const auto* average = inputs.sampledTexture(reactive->phases.average);
                        const bool ready = currentMaskReady && previousMaskReady && average && ctx->bindPassTexture2D(10, *average);
                        shader->setInt("phaseAverage", ready ? 10 : 0);
                        shader->setBool("phaseReady", ready);
                        const auto* sample = inputs.sampledTexture(reactive->phases.current);
                        const bool captured = sample && ctx->bindPassTexture2D(11, *sample);
                        shader->setInt("currentPhase", captured ? 11 : 0);
                        shader->setBool("hasCurrentPhase", captured);
                        shader->setInt("coverageHistory", 7);
                        shader->setInt("surfaceMotion", 8);
                        shader->setInt("surfaceValidity", 9);
                        ctx->bindTexture2D(7, inputs.sampledTexture(reactive->coverageHistory));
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
