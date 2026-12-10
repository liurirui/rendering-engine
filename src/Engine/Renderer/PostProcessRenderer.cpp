#include "PostProcessRenderer.h"
#include "FullscreenQuad.h"
#include <Assets/AssetManager.h>
#include <Base/Logger.h>
#include "RenderGraph/RenderGraph.h"
#include "RenderTarget.h"
#include <algorithm>
#include <array>
#include <cmath>
NAMESPACE_START


static std::unique_ptr<RenderTarget> CreateColorTarget(RenderContext& renderContext, const std::string& name,
    int width, int height, const SamplerInfo& sampler, const glm::vec4& clearColor) {
    // 所有屏幕后处理目标都通过同一个工厂构造，避免格式、采样器和清屏参数不一致。
    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = width;
    desc.height = height;
    RenderTargetColorDesc color;
    color.format = TextureFormat::RGBA32_Float;
    color.sampler = sampler;
    color.clearColor = clearColor;
    desc.colors.emplace_back(color);
    return std::unique_ptr<RenderTarget>(new RenderTarget(renderContext, desc));
}

static RenderGraphTextureDesc CreateTransientColorDesc(const std::string& name, int width, int height,
    const SamplerInfo& sampler) {
    RenderGraphTextureDesc desc;
    desc.target.debugName = name;
    desc.target.width = width;
    desc.target.height = height;
    RenderTargetColorDesc color;
    color.format = TextureFormat::RGBA32_Float;
    color.sampler = sampler;
    color.clearColor = glm::vec4(0.0f);
    desc.target.colors.emplace_back(color);
    return desc;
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
    // Keep the legacy variant available to shader-library callers.
    registerPass("highlight", "resources/shaders/post_highlight.frag");
    registerPass("downsample", "resources/shaders/post_downsample.frag");
    registerPass("scene-highlights", "resources/shaders/post_scene_highlights.frag");
    registerPass("upsample", "resources/shaders/post_upsample.frag");
    registerPass("bloom", "resources/shaders/post_bloom.frag");
    registerPass("radial-blur", "resources/shaders/post_radial_blur.frag");
    registerPass("motion-blur", "resources/shaders/post_motion_blur.frag");
    registerPass("cartoon", "resources/shaders/post_cartoon.frag");
    registerPass("ripple", "resources/shaders/post_ripple.frag");

    PipelineColorBlendAttachment pipelineColorBlendAttachment;
    pipelineColorBlendAttachment.blendState.enabled = false;
    PostProcessRenderer_graphicsPipeline.rasterizationState.cullMode = CullMode::None;
    PostProcessRenderer_graphicsPipeline.rasterizationState.blendState.attachmentsBlendState.push_back(pipelineColorBlendAttachment);

    quad_ = createFullscreenQuad(renderContext_);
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
    auto a = CreateColorTarget(renderContext_, "post/motion-a", width, height, sampler, glm::vec4(0.0f));
    if (a->isValid()) {
        auto b = CreateColorTarget(renderContext_, "post/motion-b", width, height, sampler, glm::vec4(0.0f));
        if (b->isValid()) {
            motionTargetA_ = std::move(a);
            motionTargetB_ = std::move(b);
            motionWriteA_ = true;
            return true;
        }
    }
    // Keep the current HDR input during a transient failure and throttle retries.
    retryMotionTargetsAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    return false;
}

RenderGraphResourceHandle PostProcessRenderer::addBloomPasses(RenderGraph& rg, FrameBufferInfo& sceneFBO,
    RenderGraphResourceHandle sceneOutput, const SamplerInfo& bloomSampler, const ResolvedPostProcess& settings) {
    const auto highlights = settings.sceneHighlights;
    if (!highlights && (sceneFBO.colorAttachments.size() < 2 || !sceneFBO.colorAttachments[1].texture)) {
        Logger::Error("Bloom pass skipped: scene bloom mask attachment is missing.");
        return {};
    }
    const auto* sceneColor = sceneFBO.colorAttachments.front().texture;
    const int width = sceneColor->width();
    const int height = sceneColor->height();
    constexpr int maxLevels = 5;
    int levels = 1;
    // The first downsample always exists. Stop when both axes have reached one texel.
    for (int edge = (std::max)(width, height) / 2; edge > 1 && levels < maxLevels; edge /= 2) {
        ++levels;
    }
    auto* downsample = levels > 1 || !highlights ? getShader(DownSampleShader, "downsample") : nullptr;
    auto* prefilter = highlights ? getShader(sceneHighlightsShader_, "scene-highlights") : downsample;
    auto* upsample = levels > 1 ? getShader(UpSampleShader, "upsample") : nullptr;
    auto* bloom = getShader(BloomShader, "bloom");
    if (!prefilter || (levels > 1 && (!downsample || !upsample)) || !bloom) return {};

    const RenderGraphTextureDesc bloomDesc = CreateTransientColorDesc("post/bloom", width, height, bloomSampler);
    const RenderGraphResourceHandle bloomTargetHandle = rg.createTransientRenderTarget("post.bloom", bloomDesc);
    std::array<RenderGraphResourceHandle, maxLevels> downSampleHandles;
    std::array<RenderGraphResourceHandle, maxLevels - 1> upSampleHandles;
    for (int i = 0; i < levels; ++i) {
        const int mipWidth = (std::max)(1, width / (1 << (i + 1)));
        const int mipHeight = (std::max)(1, height / (1 << (i + 1)));
        downSampleHandles[i] = rg.createTransientRenderTarget(("post.bloom-down-" + std::to_string(i)).c_str(),
            CreateTransientColorDesc("post/bloom-down-" + std::to_string(i), mipWidth, mipHeight, bloomSampler));
        if (i < levels - 1) {
            upSampleHandles[i] = rg.createTransientRenderTarget(("post.bloom-up-" + std::to_string(i)).c_str(),
                CreateTransientColorDesc("post/bloom-up-" + std::to_string(i), mipWidth, mipHeight, bloomSampler));
        }
    }
    const auto firstInput = highlights ? sceneOutput : rg.importTexture("scene.bloomMask", *sceneFBO.colorAttachments[1].texture);
    struct Input {
        RenderGraphResourceHandle texture;
        const char* sampler;
    };
    const auto scheduleBloom = [&, this](const char* name, Shader& shader, RenderGraphResourceHandle output,
        std::vector<Input> inputs, bool useTexelSize, float bloomIntensity = 0.0f,
        std::optional<BloomHighlights> extraction = std::nullopt) {
        std::vector<RenderGraphResourceAccess> resources{{output, TextureAccess::ColorAttachment}};
        for (const auto& input : inputs) resources.emplace_back(input.texture, TextureAccess::ShaderSample);
        rg.addPass(name, std::move(resources),
            [this, &rg, name, &shader, output, inputs, useTexelSize, bloomIntensity, extraction](RenderContext* context) {
                auto* target = rg.getRenderTarget(output);
                if (!target || !context->beginRendering(target->framebuffer())) return RenderGraphPassResult::Skipped;
                PostProcessRenderer_graphicsPipeline.shader = &shader;
                context->setDepthStencilState(PostProcessRenderer_depthStencilState);
                context->bindPipeline(PostProcessRenderer_graphicsPipeline);
                if (useTexelSize) {
                    shader.setVec2("textureSize", 1.0f / target->width(), 1.0f / target->height());
                }
                if (bloomIntensity > 0.0f) {
                    shader.setFloat("bloomIntensity", bloomIntensity);
                }
                if (extraction) shader.setVec2("thresholdKnee", extraction->threshold, extraction->knee);
                for (std::uint32_t slot = 0; slot < inputs.size(); ++slot) {
                    shader.setInt(inputs[slot].sampler, slot);
                    context->bindTexture2D(slot, rg.getTexture(inputs[slot].texture));
                }
                context->draw(*quad_, 0, 6);
                context->endRendering();
                return context->checkErrors(name) ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
            });
    };

    scheduleBloom(highlights ? "bloom.scene-highlights" : "bloom.downsample", *prefilter, downSampleHandles[0],
        {{firstInput, "u_texture"}}, !highlights, 0.0f, highlights);
    for (int i = 1; i < levels; ++i) {
        scheduleBloom("bloom.downsample", *downsample, downSampleHandles[i], {{downSampleHandles[i - 1], "u_texture"}}, true);
    }
    auto reconstructed = downSampleHandles[levels - 1];
    for (int i = levels - 2; i >= 0; --i) {
        scheduleBloom("bloom.upsample", *upsample, upSampleHandles[i],
            {{downSampleHandles[i], "curMipDownSampletexture"}, {reconstructed, "lastMipUpSampletexture"}}, true);
        reconstructed = upSampleHandles[i];
    }
    scheduleBloom("bloom.composite", *bloom, bloomTargetHandle,
        {{sceneOutput, "scene"}, {reconstructed, "bloomBlur"}}, false, settings.bloomIntensity);
    return bloomTargetHandle;
}

FrameColorCandidates PostProcessRenderer::render(RenderGraph& rg, FrameBufferInfo& sceneFBO,
    RenderGraphResourceHandle sceneOutput, const RenderFrameOptions& options) {
    FrameColorCandidates outputs{sceneOutput};
    const bool hadMotionHistory = motionHistoryValid_;
    motionHistoryValid_ = false;
    const auto* sceneColor = rg.getTexture(sceneOutput);
    if (!sceneColor || !quad_) return outputs;

    const int width = sceneColor->width();
    const int height = sceneColor->height();
    SamplerInfo sampler;
    sampler.addressMode = SamplerAddressMode::ClampToEdge;
    const auto settings = resolvePostProcess(options);
    RenderGraphResourceHandle bloomOutput;
    if (settings.bloomIntensity > 0.0f) {
        bloomOutput = addBloomPasses(rg, sceneFBO, sceneOutput, sampler, settings);
        if (bloomOutput.isValid()) outputs.push_back(bloomOutput);
    }

    const EffectPass pass = effectPass(settings.lensEffect);
    if (!pass.shader) return outputs;

    const auto inputs = outputs;
    std::vector<RenderGraphResourceAccess> resources{{sceneOutput, TextureAccess::ShaderSample}};
    if (bloomOutput.isValid()) resources.push_back(RenderGraphResourceAccess::sampleIfWritten(bloomOutput));
    if (settings.lensEffect == PostProcessEffect::MotionBlur) {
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
            historyInput = rg.importTexture("post.motion.history", *history->colorTexture(), true);
            resources.emplace_back(historyInput, TextureAccess::ShaderSample);
        }
        rg.addPass(pass.name, std::move(resources),
            [this, inputs, bloomOutput, target, historyInput, pass, settings](RenderContext* context,
                const RenderGraphPassInputs& passInputs) {
                const auto* input = resolveSampledFrameColor(passInputs, inputs);
                if (!input) return RenderGraphPassResult::Skipped;
                const bool hasBloom = passInputs.sampledTexture(bloomOutput) != nullptr;
                const float frameBloomIntensity = hasBloom ? settings.bloomIntensity : 0.0f;
                const auto frameHighlights = hasBloom ? settings.sceneHighlights : std::nullopt;
                const auto* previous = motionBloomIntensity_ == frameBloomIntensity && motionSceneHighlights_ == frameHighlights
                    ? passInputs.sampledTexture(historyInput) : nullptr;
                const auto result = drawEffect(*context, *target, *pass.shader, settings, *input, previous ? previous : input);
                if (result == RenderGraphPassResult::Success) {
                    motionHistoryValid_ = true;
                    motionBloomIntensity_ = frameBloomIntensity;
                    motionSceneHighlights_ = frameHighlights;
                    motionWriteA_ = !motionWriteA_;
                }
                return result;
            });
        return outputs;
    }

    const auto output = rg.createTransientRenderTarget(pass.name,
        CreateTransientColorDesc(pass.name, width, height, sampler));
    outputs.push_back(output);
    resources.emplace_back(output, TextureAccess::ColorAttachment);
    rg.addPass(pass.name, std::move(resources),
        [this, &rg, output, inputs, pass, settings](RenderContext* context, const RenderGraphPassInputs& passInputs) {
            const auto* input = resolveSampledFrameColor(passInputs, inputs);
            if (!input) return RenderGraphPassResult::Skipped;
            return drawEffect(*context, *rg.getRenderTarget(output), *pass.shader, settings, *input);
        });
    return outputs;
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
    case PostProcessEffect::MotionBlur: pass.name = "post.motion"; pass.shader = getShader(MotionBlurShader, "motion-blur"); break;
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
    // Keep the phase precise and the front bounded when the application clock runs for a long time.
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
    const ResolvedPostProcess& settings, const Texture2D& input, const Texture2D* previous) {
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
        bindRadialSettings(shader, settings.radialBlur);
    }
    if (settings.lensEffect == PostProcessEffect::Ripple) {
        bindRippleSettings(shader, settings.pixelRipple, settings.time);
    }
    context.draw(*quad_, 0, 6);
    context.endRendering();
    return context.checkErrors("post effect") ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
}

PostProcessRenderer::~PostProcessRenderer() = default;

NAMESPACE_END
