#include "PostProcessRenderer.h"
#include "Temporal/Upscaler.h"
#include "FullscreenQuad.h"
#include "MeshRenderer.h"
#include <Assets/AssetManager.h>
#include <Base/Logger.h>
#include "RenderGraph/RenderGraph.h"
#include "RenderTarget.h"
#include "RenderCommand.h"
#include <algorithm>
#include <array>
#include <cmath>
NAMESPACE_START


static RenderTargetDesc colorTargetDesc(const std::string& name, int width, int height, const SamplerInfo& sampler) {
    // 所有屏幕后处理目标都通过同一个工厂构造，避免格式、采样器和清屏参数不一致。
    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = width;
    desc.height = height;
    RenderTargetColorDesc color;
    color.format = TextureFormat::RGBA32_Float;
    color.sampler = sampler;
    desc.colors.emplace_back(color);
    return desc;
}

namespace {
struct TransientColorOutput {
    RenderGraphFramebufferHandle framebuffer;
    RenderGraphResourceHandle color;
};

TransientColorOutput createTransientColor(RenderGraph& graph, const std::string& name, const RenderTargetDesc& desc) {
    const auto output = graph.createTransientFramebuffer(name.c_str(), desc);
    return {output.framebuffer, output.colors.front()};
}
}

PostProcessRenderer::PostProcessRenderer(RenderContext& renderContext, AssetManager& assetManager)
    : renderContext_(renderContext), shaders_(assetManager.getShaderLibrary()) {
	// 后处理目标保存线性 HDR，供显示阶段消费。
	PostProcessRenderer_depthStencilState.depthTest = false;
    PostProcessRenderer_depthStencilState.depthWrite = false;
    const std::string technique = ShaderLibrary::PostProcessShaderName();
    const auto registerPass = [&](const char* variant, const char* fragment) {
        shaders_.registerPass(technique + "/" + variant, ShaderPassType::Forward,
            { "resources/shaders/fullscreen.vert", fragment, "" });
    };
    // 保留旧版变体，供着色器库的调用方选择。
    registerPass("ssaa", "resources/shaders/post_ssaa.frag");
    registerPass("highlight", "resources/shaders/post_highlight.frag");
    registerPass("downsample", "resources/shaders/post_downsample.frag");
    registerPass("scene-highlights", "resources/shaders/post_scene_highlights.frag");
    registerPass("upsample", "resources/shaders/post_upsample.frag");
    registerPass("bloom", "resources/shaders/post_bloom.frag");
    registerPass("radial-blur", "resources/shaders/post_radial_blur.frag");
    registerPass("motion-blur", "resources/shaders/post_motion_blur.frag");
    registerPass("shutter-blur", "resources/shaders/post_shutter_blur.frag");
    registerPass("cartoon", "resources/shaders/post_cartoon.frag");
    registerPass("ripple", "resources/shaders/post_ripple.frag");

    PipelineColorBlendAttachment pipelineColorBlendAttachment;
    pipelineColorBlendAttachment.blendState.enabled = false;
    PostProcessRenderer_graphicsPipeline.rasterizationState.cullMode = CullMode::None;
    PostProcessRenderer_graphicsPipeline.rasterizationState.blendState.attachmentsBlendState.push_back(pipelineColorBlendAttachment);

    quad_ = createFullscreenQuad(renderContext_);
}

bool PostProcessRenderer::prepareSsaa() {
    return quad_ && getShader(ssaaShader_, "ssaa");
}

RenderGraphResourceHandle PostProcessRenderer::resolveSsaa(RenderGraph& graph, const FrameColorCandidates& inputs,
    RenderTarget& target, SsaaFilter filter) {
    const auto output = graph.importTexture("post.ssaa", *target.colorTexture());
    std::vector<RenderGraphResourceAccess> uses{{output, TextureAccess::ColorAttachment}};
    for (auto input : inputs) uses.push_back(RenderGraphResourceAccess::sampleIfWritten(input));
    graph.addPass("post.ssaa", std::move(uses),
        [this, &target, inputs, filter](RenderContext* context, const RenderGraphPassInputs& ready) {
            const auto* input = resolveSampledFrameColor(ready, inputs);
            if (!input || !context->beginRendering(target.framebuffer())) return RenderGraphPassResult::Skipped;
            bool bound = false;
            const bool drawn = runRenderCommand("post.ssaa", [&] {
                PostProcessRenderer_graphicsPipeline.shader = ssaaShader_.get();
                context->setDepthStencilState(PostProcessRenderer_depthStencilState);
                context->bindPipeline(PostProcessRenderer_graphicsPipeline);
                ssaaShader_->use();
                ssaaShader_->setInt("sceneTexture", 0);
                ssaaShader_->setInt("tent", filter == SsaaFilter::Tent ? 1 : 0);
                ssaaShader_->setVec2("displayExtent", float(target.width()), float(target.height()));
                bound = context->bindPassTexture2D(0, *input);
                if (bound) context->draw(*quad_, 0, 6);
            });
            if (bound) context->restorePassTexture2D(0);
            const bool ended = runRenderCommand("post.ssaa", [&] { context->endRendering(); });
            return context->checkErrors("post.ssaa") && drawn && bound && ended
                ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    return output;
}

void PostProcessRenderer::releaseMotionTargets() {
    motionTargetA_.reset();
    motionTargetB_.reset();
    motionHistoryValid_ = false;
    retryMotionTargetsAt_ = (std::chrono::steady_clock::time_point::min)();
}

bool PostProcessRenderer::allocateMotionTargets(int width, int height) {
    if (std::chrono::steady_clock::now() < retryMotionTargetsAt_) return false;
    SamplerInfo sampler;
    sampler.addressMode = SamplerAddressMode::ClampToEdge;
    auto a = std::make_unique<RenderTarget>(renderContext_, colorTargetDesc("post/motion-a", width, height, sampler));
    if (a->isValid()) {
        auto b = std::make_unique<RenderTarget>(renderContext_, colorTargetDesc("post/motion-b", width, height, sampler));
        if (b->isValid()) {
            motionTargetA_ = std::move(a);
            motionTargetB_ = std::move(b);
            motionWriteA_ = true;
            return true;
        }
    }
    // 暂时失败时保留当前 HDR 输入，并限制重试频率。
    retryMotionTargetsAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    return false;
}

RenderGraphResourceHandle PostProcessRenderer::addBloomPasses(RenderGraph& rg, const ScenePassOutput& scene,
    int width, int height, glm::ivec2 pyramid, const SamplerInfo& bloomSampler, const ResolvedPostProcess& settings,
    const FrameColorCandidates& reconstructions, glm::vec2 jitterUV, FrameColorCoordinates* coordinates) {
    const auto highlights = settings.sceneHighlights;
    if (!highlights && !rg.getTexture(scene.emissiveMask)) {
        Logger::Error("Bloom pass skipped: scene bloom mask attachment is missing.");
        return {};
    }
    constexpr int maxLevels = 5;
    int levels = 1;
    // 始终保留第一层下采样，两个维度都缩到一个纹素时停止。
    for (int edge = (std::max)(pyramid.x, pyramid.y) / 2; edge > 1 && levels < maxLevels; edge /= 2) {
        ++levels;
    }
    // SSAA 和原生奇数尺寸的首层都需要覆盖完整源足迹。重建路径的遮罩仍须跟随底图抖动偏移。
    const bool integrate = pyramid != glm::ivec2(width, height) ||
        (reconstructions.empty() && (width % 2 != 0 || height % 2 != 0));
    if (integrate && !ssaaBloomShader_) {
        ShaderHandle handle(std::string(ShaderLibrary::PostProcessShaderName()) + "/scene-highlights");
        ssaaBloomShader_ = shaders_.getPassStrict(handle, ShaderPassType::Forward, {"ENGINE_SSAA_BLOOM"});
    }
    auto* downsample = levels > 1 || (!integrate && !highlights) ? getShader(DownSampleShader, "downsample") : nullptr;
    auto* prefilter = integrate ? ssaaBloomShader_.get() :
        highlights ? getShader(sceneHighlightsShader_, "scene-highlights") : downsample;
    auto* upsample = levels > 1 ? getShader(UpSampleShader, "upsample") : nullptr;
    auto* bloom = getShader(BloomShader, "bloom");
    if (!prefilter || (levels > 1 && (!downsample || !upsample)) || !bloom) return {};

    const auto bloomOutput = createTransientColor(rg, "post.bloom", colorTargetDesc("post/bloom", width, height, bloomSampler));
    std::array<TransientColorOutput, maxLevels> downSampleHandles;
    std::array<TransientColorOutput, maxLevels - 1> upSampleHandles;
    for (int i = 0; i < levels; ++i) {
        const int mipWidth = (std::max)(1, pyramid.x / (1 << (i + 1)));
        const int mipHeight = (std::max)(1, pyramid.y / (1 << (i + 1)));
        downSampleHandles[i] = createTransientColor(rg, "post.bloom-down-" + std::to_string(i),
            colorTargetDesc("post/bloom-down-" + std::to_string(i), mipWidth, mipHeight, bloomSampler));
        if (i < levels - 1) {
            upSampleHandles[i] = createTransientColor(rg, "post.bloom-up-" + std::to_string(i),
                colorTargetDesc("post/bloom-up-" + std::to_string(i), mipWidth, mipHeight, bloomSampler));
        }
    }
    const auto firstInput = highlights ? scene.hdr : scene.emissiveMask;
    struct Input {
        RenderGraphResourceHandle texture;
        const char* sampler;
    };
    const auto scheduleBloom = [&, this](const char* name, Shader& shader, TransientColorOutput output,
        std::vector<Input> inputs, bool useTexelSize, float bloomIntensity = 0.0f,
        std::optional<BloomHighlights> extraction = std::nullopt) {
        const bool firstMask = !highlights && inputs.front().texture == scene.emissiveMask;
        const bool downsampling = &shader == downsample;
        std::vector<RenderGraphResourceAccess> resources{{output.color, TextureAccess::ColorAttachment}};
        for (const auto& input : inputs) {
            resources.emplace_back(input.texture, TextureAccess::ShaderSample);
        }
        const bool readsScene = inputs.front().texture == scene.hdr;
        if (firstMask || readsScene) {
            for (auto candidate : reconstructions) resources.push_back(RenderGraphResourceAccess::sampleIfWritten(candidate));
        }
        rg.addPass(name, std::move(resources),
            [this, &rg, name, &shader, output, inputs, useTexelSize, bloomIntensity, extraction,
                firstMask, downsampling, readsScene, reconstructions, jitterUV, coordinates, finalColor = bloomOutput.color]
            (RenderContext* context, const RenderGraphPassInputs& passInputs) {
                auto* target = rg.framebufferTarget(output.framebuffer);
                if (!target || !context->beginRendering(target->framebuffer())) return RenderGraphPassResult::Skipped;
                PostProcessRenderer_graphicsPipeline.shader = &shader;
                context->setDepthStencilState(PostProcessRenderer_depthStencilState);
                context->bindPipeline(PostProcessRenderer_graphicsPipeline);
                if (useTexelSize) {
                    shader.setVec2("textureSize", 1.0f / target->width(), 1.0f / target->height());
                }
                const auto reconstructed = selectSampledFrameColor(passInputs, reconstructions);
                if (downsampling) {
                    const auto offset = firstMask && reconstructed.texture ? jitterUV : glm::vec2(0.f);
                    shader.setVec2("sourceOffsetUV", offset.x, offset.y);
                }
                if (bloomIntensity > 0.0f) {
                    shader.setFloat("bloomIntensity", bloomIntensity);
                }
                if (&shader == ssaaBloomShader_.get()) {
                    shader.setVec2("firstLevelExtent", float(target->width()), float(target->height()));
                    shader.setInt("extractHighlights", extraction ? 1 : 0);
                }
                if (extraction) shader.setVec2("thresholdKnee", extraction->threshold, extraction->knee);
                for (std::uint32_t slot = 0; slot < inputs.size(); ++slot) {
                    shader.setInt(inputs[slot].sampler, slot);
                    const auto* preferred = slot == 0 && readsScene ? reconstructed.texture : nullptr;
                    context->bindTexture2D(slot, preferred ? preferred : passInputs.sampledTexture(inputs[slot].texture));
                }
                context->draw(*quad_, 0, 6);
                context->endRendering();
                if (!context->checkErrors(name)) return RenderGraphPassResult::Failed;
                if (coordinates && output.color == finalColor && reconstructed.texture)
                    coordinates->inherit(output.color, reconstructed.handle);
                return RenderGraphPassResult::Success;
            });
    };

    scheduleBloom(highlights ? "bloom.scene-highlights" : "bloom.downsample", *prefilter, downSampleHandles[0],
        {{firstInput, "u_texture"}}, !highlights && !integrate, 0.0f, highlights);
    for (int i = 1; i < levels; ++i) {
        scheduleBloom("bloom.downsample", *downsample, downSampleHandles[i], {{downSampleHandles[i - 1].color, "u_texture"}}, true);
    }
    auto reconstructed = downSampleHandles[levels - 1].color;
    for (int i = levels - 2; i >= 0; --i) {
        scheduleBloom("bloom.upsample", *upsample, upSampleHandles[i],
            {{downSampleHandles[i].color, "curMipDownSampletexture"}, {reconstructed, "lastMipUpSampletexture"}}, true);
        reconstructed = upSampleHandles[i].color;
    }
    scheduleBloom("bloom.composite", *bloom, bloomOutput,
        {{scene.hdr, "scene"}, {reconstructed, "bloomBlur"}}, false, settings.bloomIntensity);
    return bloomOutput.color;
}

FrameColorCandidates PostProcessRenderer::render(RenderGraph& rg, const ScenePassOutput& scene,
    const RenderFrameOptions& options, const UpscaleOutput& reconstruction, glm::vec2 jitterUV,
    const std::optional<ShutterBlurInputs>& shutter, FrameColorCoordinates* coordinates, glm::ivec2 ssaaDisplay) {
    FrameColorCandidates outputs{scene.hdr};
    FrameColorCandidates reconstructions;
    if (reconstruction.fallback.isValid()) reconstructions.push_back(reconstruction.fallback);
    if (reconstruction.hdr.isValid()) reconstructions.push_back(reconstruction.hdr);
    outputs.insert(outputs.end(), reconstructions.begin(), reconstructions.end());
    if (coordinates) {
        for (const auto color : reconstructions) coordinates->markStable(color);
    }
    const bool hadMotionHistory = motionHistoryValid_;
    motionHistoryValid_ = false;
    const auto* sceneColor = rg.getTexture(scene.hdr);
    if (!sceneColor || !quad_) return outputs;

    const glm::ivec2 internal(sceneColor->width(), sceneColor->height());
    // SSAA 的镜头参数以显示像素计，合成仍保留全分辨率 HDR。金字塔层宽决定泛光的显示半径。
    const auto sceneExtent = ssaaDisplay.x > 0 ? ssaaDisplay : internal;
    // 泛光和无深度镜头效果保留已重建的 HDR 网格。用场景像素配置的参数仍以场景尺寸换算。
    const auto outputExtent = reconstruction.hdr.isValid() ? reconstruction.extent : internal;
    const int width = outputExtent.x;
    const int height = outputExtent.y;
    SamplerInfo sampler;
    sampler.addressMode = SamplerAddressMode::ClampToEdge;
    const auto settings = resolvePostProcess(options);
    RenderGraphResourceHandle bloomOutput;
    if (settings.bloomIntensity > 0.0f) {
        bloomOutput = addBloomPasses(rg, scene, width, height, ssaaDisplay.x > 0 ? ssaaDisplay : outputExtent,
            sampler, settings, reconstructions, jitterUV, coordinates);
        if (bloomOutput.isValid()) outputs.push_back(bloomOutput);
    }

    if (settings.lensEffect == PostProcessEffect::ShutterBlur) {
        if (shutter) addShutterBlur(rg, outputs, scene, *shutter, options.shutterBlur,
            internal.x, internal.y, sampler, coordinates);
        return outputs;
    }
    // 时域重建优先提供帧历史，避免同时对 HDR 做全强度残影累加。
    if (options.requestsTemporalReconstruction() && settings.lensEffect == PostProcessEffect::Afterimage) return outputs;
    const EffectPass pass = effectPass(settings.lensEffect);
    if (!pass.shader) return outputs;

    const auto inputs = outputs;
    std::vector<RenderGraphResourceAccess> resources{{scene.hdr, TextureAccess::ShaderSample}};
    for (auto candidate : reconstructions) resources.push_back(RenderGraphResourceAccess::sampleIfWritten(candidate));
    if (bloomOutput.isValid()) resources.push_back(RenderGraphResourceAccess::sampleIfWritten(bloomOutput));
    if (settings.lensEffect == PostProcessEffect::Afterimage) {
        const bool hasMatchingTargets = motionTargetA_ &&
            motionTargetA_->width() == width && motionTargetA_->height() == height;
        if (!hasMatchingTargets && !allocateMotionTargets(width, height)) return outputs;
        const bool useMotionHistory = hasMatchingTargets && hadMotionHistory;
        auto* target = motionWriteA_ ? motionTargetA_.get() : motionTargetB_.get();
        auto* history = motionWriteA_ ? motionTargetB_.get() : motionTargetA_.get();
        const auto output = rg.importTexture("post.motion.output", *target->colorTexture());
        outputs.push_back(output);
        resources.emplace_back(output, TextureAccess::ColorAttachment);
        RenderGraphResourceHandle historyInput;
        if (useMotionHistory) {
            historyInput = rg.importInitializedTexture("post.motion.history", *history->colorTexture());
            resources.emplace_back(historyInput, TextureAccess::ShaderSample);
        }
        rg.addPass(pass.name, std::move(resources),
            [this, inputs, bloomOutput, target, historyInput, pass, settings, sceneExtent, coordinates, output](RenderContext* context,
                const RenderGraphPassInputs& passInputs) {
                const auto input = selectSampledFrameColor(passInputs, inputs);
                if (!input.texture) return RenderGraphPassResult::Skipped;
                const bool hasBloom = passInputs.sampledTexture(bloomOutput) != nullptr;
                const float frameBloomIntensity = hasBloom ? settings.bloomIntensity : 0.0f;
                const auto frameHighlights = hasBloom ? settings.sceneHighlights : std::nullopt;
                const auto* previous = motionBloomIntensity_ == frameBloomIntensity && motionSceneHighlights_ == frameHighlights
                    ? passInputs.sampledTexture(historyInput) : nullptr;
                const auto result = drawEffect(*context, *target, *pass.shader, settings, *input.texture, sceneExtent,
                    previous ? previous : input.texture);
                if (result == RenderGraphPassResult::Success) {
                    if (coordinates) coordinates->inherit(output, input.handle);
                    motionHistoryValid_ = true;
                    motionBloomIntensity_ = frameBloomIntensity;
                    motionSceneHighlights_ = frameHighlights;
                    motionWriteA_ = !motionWriteA_;
                }
                return result;
            }, RenderGraphPassPurpose::SideEffect);
        return outputs;
    }

    const auto output = createTransientColor(rg, pass.name, colorTargetDesc(pass.name, width, height, sampler));
    outputs.push_back(output.color);
    resources.emplace_back(output.color, TextureAccess::ColorAttachment);
    rg.addPass(pass.name, std::move(resources),
        [this, &rg, output, inputs, pass, settings, sceneExtent, coordinates](RenderContext* context, const RenderGraphPassInputs& passInputs) {
            const auto input = selectSampledFrameColor(passInputs, inputs);
            auto* target = rg.framebufferTarget(output.framebuffer);
            if (!input.texture || !target) return RenderGraphPassResult::Skipped;
            const auto result = drawEffect(*context, *target, *pass.shader, settings, *input.texture, sceneExtent);
            if (coordinates && result == RenderGraphPassResult::Success) coordinates->inherit(output.color, input.handle);
            return result;
        });
    return outputs;
}

DepthOfFieldOutput PostProcessRenderer::addDepthOfField(RenderGraph& graph, const FrameColorCandidates& hdr,
    RenderGraphResourceHandle depth, const FrameColorCoordinates& coordinates,
    glm::ivec2 lensExtent, glm::ivec2 displayExtent, glm::vec2 jitterUV, const CameraView& camera, const DepthOfFieldOptions& settings) {
    return quad_ ? scheduleDepthOfField(graph, shaders_, *quad_, hdr, depth, coordinates, lensExtent, displayExtent, jitterUV, camera, settings)
        : DepthOfFieldOutput{};
}

void PostProcessRenderer::addShutterBlur(RenderGraph& graph, FrameColorCandidates& outputs, const ScenePassOutput& scene,
    const ShutterBlurInputs& inputs, const ShutterBlurOptions& options, int width, int height, const SamplerInfo& sampler,
    FrameColorCoordinates* coordinates) {
    constexpr auto name = "post.shutter";
    auto* shader = getShader(shutterBlurShader_, "shutter-blur");
    if (!shader || !scene.singleSampleDepth.isValid()) return;
    const auto colorInputs = outputs;
    const auto output = createTransientColor(graph, name, colorTargetDesc(name, width, height, sampler));
    outputs.push_back(output.color);
    std::vector<RenderGraphResourceAccess> resources{
        {scene.singleSampleDepth, TextureAccess::ShaderSample}, {inputs.velocity, TextureAccess::ShaderSample},
        {inputs.validity, TextureAccess::ShaderSample}, {output.color, TextureAccess::ColorAttachment}};
    for (auto color : colorInputs) resources.push_back(RenderGraphResourceAccess::sampleIfWritten(color));

    graph.addPass(name, std::move(resources), [this, &graph, shader, colorInputs, output, inputs,
        depth = scene.singleSampleDepth, options, name, coordinates](RenderContext* context, const RenderGraphPassInputs& pass) {
        const auto color = selectSampledFrameColor(pass, colorInputs);
        const auto* depthTexture = pass.sampledTexture(depth);
        const auto* velocity = pass.sampledTexture(inputs.velocity);
        const auto* validity = pass.sampledTexture(inputs.validity);
        auto* target = graph.framebufferTarget(output.framebuffer);
        if (!color.texture || !depthTexture || !velocity || !validity || !target ||
            !context->beginRendering(target->framebuffer())) return RenderGraphPassResult::Skipped;

        const bool drawn = runRenderCommand(name, [&] {
            PostProcessRenderer_graphicsPipeline.shader = shader;
            context->setDepthStencilState(PostProcessRenderer_depthStencilState);
            context->bindPipeline(PostProcessRenderer_graphicsPipeline);
            shader->use();
            const std::array textures{color.texture, depthTexture, velocity, validity};
            const std::array uniforms{"sceneTexture", "sceneDepth", "velocityTexture", "validityTexture"};
            for (int i = 0; i < int(textures.size()); ++i) {
                shader->setInt(uniforms[i], i);
                context->bindTexture2D(i, textures[i]);
            }
            shader->setFloat("shutterOverFrameTime", inputs.shutterOverFrameTime);
            shader->setVec2("pixelsPerDisplay", inputs.pixelsPerDisplay);
            shader->setFloat("maxRadiusPx", glm::min(options.maxRadiusPx, 128.f));
            shader->setInt("samplePairs", (std::clamp(options.samples, 3, 33) - 1) / 2);
            shader->setVec2("projectionZ", inputs.projectionZ);
            shader->setVec2("transparentMinUV", glm::vec2(inputs.transparentBounds));
            shader->setVec2("transparentMaxUV", inputs.transparentBounds.z, inputs.transparentBounds.w);
            context->draw(*quad_, 0, 6);
        });
        const bool ended = runRenderCommand(name, [&] { context->endRendering(); });
        if (!context->checkErrors(name) || !drawn || !ended) return RenderGraphPassResult::Failed;
        if (coordinates) coordinates->inherit(output.color, color.handle);
        return RenderGraphPassResult::Success;
    });
}

Shader* PostProcessRenderer::getShader(std::shared_ptr<Shader>& cached, const char* variant) {
    if (!cached) {
        const std::string technique = std::string(ShaderLibrary::PostProcessShaderName()) + "/" + variant;
        cached = shaders_.getPassStrict(ShaderHandle(technique), ShaderPassType::Forward);
    }
    return cached.get();
}

PostProcessRenderer::EffectPass PostProcessRenderer::effectPass(PostProcessEffect effect) {
    EffectPass pass;
    switch (effect) {
    case PostProcessEffect::RadialBlur: pass.name = "post.radial"; pass.shader = getShader(RadialBlurShader, "radial-blur"); break;
    case PostProcessEffect::Afterimage: pass.name = "post.motion"; pass.shader = getShader(afterimageShader_, "motion-blur"); break;
    case PostProcessEffect::Cartoon: pass.name = "post.cartoon"; pass.shader = getShader(CartoonShader, "cartoon"); break;
    case PostProcessEffect::Ripple: pass.name = "post.ripple"; pass.shader = getShader(RippleShader, "ripple"); break;
    default: break;
    }
    return pass;
}

static float unitValue(float value, float fallback) {
    return std::isfinite(value) ? glm::clamp(value, 0.0f, 1.0f) : fallback;
}

static float nonnegativeValue(float value, float fallback) {
    return std::isfinite(value) ? (std::max)(0.0f, value) : fallback;
}

static void bindRadialSettings(Shader& shader, const RadialBlurOptions& radial) {
    const RadialBlurOptions defaults;
    shader.setVec2("center", unitValue(radial.centerUV.x, defaults.centerUV.x),
        unitValue(radial.centerUV.y, defaults.centerUV.y));
    shader.setFloat("strength", unitValue(radial.strength, defaults.strength));
    const auto& filter = radial.pixelFilter;
    if (!filter.enabled) {
        shader.setInt("pixelTaps", 0);
        return;
    }

    const float inner = nonnegativeValue(filter.innerRadiusPx, 0.0f);
    const float outer = (std::max)(inner, nonnegativeValue(filter.outerRadiusPx, 0.0f));
    shader.setVec2("radiusRangePx", inner, outer);
    shader.setFloat("maxLengthPx", nonnegativeValue(filter.maxLengthPx, defaults.pixelFilter.maxLengthPx));
    shader.setFloat("sourceWeight", unitValue(filter.sourceWeight, defaults.pixelFilter.sourceWeight));
    const auto taps = filter.samples;
    shader.setInt("pixelTaps", taps == RadialSampleCount::Four || taps == RadialSampleCount::Sixteen
        ? static_cast<int>(taps) : static_cast<int>(RadialSampleCount::Ten));
}

static void bindRippleSettings(Shader& shader, const PixelRippleOptions& ripple, float time) {
    shader.setInt("pixelRipple", ripple.enabled ? 1 : 0);
    if (!ripple.enabled) {
        shader.setVec2("rippleCenter", glm::vec2(0.5f, 0.5f));
        shader.setFloat("time", time);
        shader.setFloat("waveAmplitude", 0.02f);
        shader.setFloat("waveFrequency", 20.0f);
        shader.setFloat("waveSpeed", 5.0f);
        return;
    }
    const PixelRippleOptions defaults;
    const float radius = nonnegativeValue(ripple.radiusPx, defaults.radiusPx);
    const float wavelength = (std::max)(1.0f, nonnegativeValue(ripple.wavelengthPx, defaults.wavelengthPx));
    const float speed = nonnegativeValue(ripple.speedPxPerSecond, defaults.speedPxPerSecond);
    const float start = std::isfinite(ripple.startTimeSeconds) ? ripple.startTimeSeconds : 0.0f;
    const double age = std::isfinite(time) ? (std::max)(0.0, static_cast<double>(time) - start) : 0.0;
    // 应用长时间运行时，仍需保持相位精度并限制波前范围。
    const double travel = age * speed;
    shader.setVec2("rippleCenter", unitValue(ripple.centerUV.x, defaults.centerUV.x),
        unitValue(ripple.centerUV.y, defaults.centerUV.y));
    shader.setFloat("amplitudePx", nonnegativeValue(ripple.amplitudePx, defaults.amplitudePx));
    shader.setFloat("wavelengthPx", wavelength);
    shader.setFloat("radiusPx", radius);
    shader.setFloat("frontPx", static_cast<float>((std::min)(travel, static_cast<double>(radius))));
    shader.setFloat("phasePx", static_cast<float>(std::fmod(travel, wavelength)));
}

RenderGraphPassResult PostProcessRenderer::drawEffect(RenderContext& context, RenderTarget& target, Shader& shader,
    const ResolvedPostProcess& settings, const Texture2D& input, glm::ivec2 sceneExtent, const Texture2D* previous) {
    PostProcessRenderer_graphicsPipeline.shader = &shader;
    if (!context.beginRendering(target.framebuffer())) return RenderGraphPassResult::Skipped;
    context.setDepthStencilState(PostProcessRenderer_depthStencilState);
    context.bindPipeline(PostProcessRenderer_graphicsPipeline);
    shader.use();
    shader.setInt("sceneTexture", 0);
    context.bindTexture2D(0, &input);
    if (previous) {
        shader.setInt("lastTexture", 1);
        context.bindTexture2D(1, previous);
    }
    if (settings.lensEffect == PostProcessEffect::RadialBlur) {
        shader.setVec2("sceneExtent", glm::vec2(sceneExtent));
        bindRadialSettings(shader, settings.radialBlur);
    }
    if (settings.lensEffect == PostProcessEffect::Ripple) {
        shader.setVec2("sceneExtent", glm::vec2(sceneExtent));
        bindRippleSettings(shader, settings.pixelRipple, settings.time);
    }
    context.draw(*quad_, 0, 6);
    context.endRendering();
    return context.checkErrors("post effect") ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
}

PostProcessRenderer::~PostProcessRenderer() = default;

NAMESPACE_END
