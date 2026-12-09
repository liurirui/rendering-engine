#include "PostProcessRenderer.h"
#include "FullscreenQuad.h"
#include <Assets/AssetManager.h>
#include <Base/Logger.h>
#include "RenderGraph/RenderGraph.h"
#include "RenderTarget.h"
#include <algorithm>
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
    registerPass("highlight", "resources/shaders/post_highlight.frag");
    registerPass("downsample", "resources/shaders/post_downsample.frag");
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
    // Keep showing Bloom during a transient failure without attempting large allocations every frame.
    retryMotionTargetsAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    return false;
}

FrameColorCandidates PostProcessRenderer::render(RenderGraph& rg, FrameBufferInfo& sceneFBO,
    RenderGraphResourceHandle sceneOutput, const RenderFrameOptions& options) {
    FrameColorCandidates outputs{sceneOutput};
    const bool hadMotionHistory = motionHistoryValid_;
    motionHistoryValid_ = false;
    if (!sceneOutput.isValid() || options.effect == PostProcessEffect::None || !quad_) return outputs;
    if (sceneFBO.colorAttachments.size() < 2 || !sceneFBO.colorAttachments[0].texture || !sceneFBO.colorAttachments[1].texture) {
        Logger::Error("Bloom pass skipped: scene color or bloom mask attachment is missing.");
        return outputs;
    }
    const auto* sceneColor = sceneFBO.colorAttachments.front().texture;
    auto* highlight = getShader(HightLightShader, "highlight");
    auto* downsample = getShader(DownSampleShader, "downsample");
    auto* upsample = getShader(UpSampleShader, "upsample");
    auto* bloom = getShader(BloomShader, "bloom");
    if (!highlight || !downsample || !upsample || !bloom) return outputs;

    // Bloom is the common input for the other post effects.
    SamplerInfo bloomSampler;
    bloomSampler.mipmapMode = MipmapMode::None;
    bloomSampler.addressMode = SamplerAddressMode::ClampToEdge;
    const int width = sceneColor->width();
    const int height = sceneColor->height();
    const RenderGraphTextureDesc bloomDesc = CreateTransientColorDesc("post/bloom", width, height, bloomSampler);
    const RenderGraphTextureDesc highlightDesc = CreateTransientColorDesc("post/highlight", width, height, bloomSampler);
    const RenderGraphResourceHandle bloomTargetHandle = rg.createTransientRenderTarget("post.bloom", bloomDesc);
    outputs.push_back(bloomTargetHandle);
    const RenderGraphResourceHandle highlightTargetHandle = rg.createTransientRenderTarget("post.highlight", highlightDesc);
    std::array<RenderGraphResourceHandle, bloomLevel> downSampleHandles;
    std::array<RenderGraphResourceHandle, bloomLevel - 1> upSampleHandles;
    for (int i = 0; i < bloomLevel; ++i) {
        const int mipWidth = (std::max)(1, width / (1 << (i + 1)));
        const int mipHeight = (std::max)(1, height / (1 << (i + 1)));
        downSampleHandles[i] = rg.createTransientRenderTarget(("post.bloom-down-" + std::to_string(i)).c_str(),
            CreateTransientColorDesc("post/bloom-down-" + std::to_string(i), mipWidth, mipHeight, bloomSampler));
        if (i < bloomLevel - 1) {
            upSampleHandles[i] = rg.createTransientRenderTarget(("post.bloom-up-" + std::to_string(i)).c_str(),
                CreateTransientColorDesc("post/bloom-up-" + std::to_string(i), mipWidth, mipHeight, bloomSampler));
        }
    }
    const auto bloomMask = rg.importTexture("scene.bloomMask", *sceneFBO.colorAttachments[1].texture);
    struct Input {
        RenderGraphResourceHandle texture;
        const char* sampler;
    };
    const auto scheduleBloom = [&, this](const char* name, Shader& shader, RenderGraphResourceHandle output,
        std::vector<Input> inputs, bool useTexelSize) {
        std::vector<RenderGraphResourceAccess> resources{{output, TextureAccess::ColorAttachment}};
        for (const auto& input : inputs) resources.emplace_back(input.texture, TextureAccess::ShaderSample);
        rg.addPass(name, &sceneFBO, std::move(resources),
            [this, &rg, name, &shader, output, inputs, useTexelSize](RenderContext* context) {
                for (const auto& input : inputs) {
                    if (!rg.wasWritten(input.texture) || !rg.getTexture(input.texture)) return;
                }
                auto* target = rg.getRenderTarget(output);
                if (!target || !context->beginRendering(target->framebuffer())) return;
                PostProcessRenderer_graphicsPipeline.shader = &shader;
                context->setDepthStencilState(PostProcessRenderer_depthStencilState);
                context->bindPipeline(PostProcessRenderer_graphicsPipeline);
                if (useTexelSize) {
                    shader.setVec2("textureSize", 1.0f / target->width(), 1.0f / target->height());
                }
                for (std::uint32_t slot = 0; slot < inputs.size(); ++slot) {
                    shader.setInt(inputs[slot].sampler, slot);
                    context->bindTexture2D(slot, rg.getTexture(inputs[slot].texture));
                }
                context->draw(*quad_, 0, 6);
                context->endRendering();
                if (context->checkErrors(name)) {
                    rg.markWritten(output);
                }
            });
    };

    scheduleBloom("bloom.highlight", *highlight, highlightTargetHandle, {{bloomMask, "sceneBloomMask"}}, false);
    for (int i = 0; i < bloomLevel; ++i) {
        const auto input = i == 0 ? highlightTargetHandle : downSampleHandles[i - 1];
        scheduleBloom("bloom.downsample", *downsample, downSampleHandles[i], {{input, "u_texture"}}, true);
    }
    for (int i = bloomLevel - 2; i >= 0; --i) {
        const auto lowerMip = i == bloomLevel - 2 ? downSampleHandles[i + 1] : upSampleHandles[i + 1];
        scheduleBloom("bloom.upsample", *upsample, upSampleHandles[i],
            {{downSampleHandles[i], "curMipDownSampletexture"}, {lowerMip, "lastMipUpSampletexture"}}, true);
    }
    scheduleBloom("bloom.composite", *bloom, bloomTargetHandle,
        {{sceneOutput, "scene"}, {upSampleHandles[0], "bloomBlur"}}, false);

    const EffectPass pass = effectPass(options.effect);
    if (!pass.shader) return outputs;

    if (options.effect == PostProcessEffect::MotionBlur) {
        const bool hasMatchingTargets = motionTargetA_ &&
            motionTargetA_->width() == width && motionTargetA_->height() == height;
        if (!hasMatchingTargets && !allocateMotionTargets(width, height)) return outputs;
        const bool useMotionHistory = hasMatchingTargets && hadMotionHistory;
        auto* target = motionWriteA_ ? motionTargetA_.get() : motionTargetB_.get();
        auto* history = motionWriteA_ ? motionTargetB_.get() : motionTargetA_.get();
        const auto output = rg.importTexture("post.motion.output", *target->colorTexture());
        outputs.push_back(output);
        std::vector<RenderGraphResourceAccess> resources{
            {bloomTargetHandle, TextureAccess::ShaderSample}, {output, TextureAccess::ColorAttachment}};
        if (useMotionHistory) {
            const auto input = rg.importTexture("post.motion.history", *history->colorTexture());
            resources.emplace_back(input, TextureAccess::ShaderSample);
        }
        rg.addPass(pass.name, target, std::move(resources),
            [this, &rg, output, bloomTargetHandle, target, history, useMotionHistory, pass, options](RenderContext* context) {
                if (!rg.wasWritten(bloomTargetHandle)) return;
                const auto* input = rg.getTexture(bloomTargetHandle);
                const auto* previous = useMotionHistory ? history->colorTexture() : input;
                if (drawEffect(*context, *target, *pass.shader, options, *input, previous)) {
                    rg.markWritten(output);
                    motionHistoryValid_ = true;
                    motionWriteA_ = !motionWriteA_;
                }
            });
        return outputs;
    }

    const auto output = rg.createTransientRenderTarget(pass.name,
        CreateTransientColorDesc(pass.name, width, height, bloomSampler));
    outputs.push_back(output);
    rg.addPass(pass.name, &sceneFBO,
        {{bloomTargetHandle, TextureAccess::ShaderSample}, {output, TextureAccess::ColorAttachment}},
        [this, &rg, output, bloomTargetHandle, pass, options](RenderContext* context) {
            auto* target = rg.getRenderTarget(output);
            if (rg.wasWritten(bloomTargetHandle) && target &&
                drawEffect(*context, *target, *pass.shader, options, *rg.getTexture(bloomTargetHandle))) {
                rg.markWritten(output);
            }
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

bool PostProcessRenderer::drawEffect(RenderContext& context, RenderTarget& target, Shader& shader,
    const RenderFrameOptions& options, const Texture2D& input, const Texture2D* previous) {
    PostProcessRenderer_graphicsPipeline.shader = &shader;
    if (!context.beginRendering(target.framebuffer())) return false;
    context.setDepthStencilState(PostProcessRenderer_depthStencilState);
    context.bindPipeline(PostProcessRenderer_graphicsPipeline);
    shader.use();
    shader.setInt("sceneTexture", 0);
    context.bindTexture2D(0, &input);
    if (previous) {
        shader.setInt("lastTexture", 1);
        context.bindTexture2D(1, previous);
    }
    if (options.effect == PostProcessEffect::RadialBlur) {
        shader.setVec2("center", 0.5f, 0.5f);
        shader.setFloat("strength", 0.3f);
    }
    if (options.effect == PostProcessEffect::Ripple) {
        shader.setVec2("rippleCenter", glm::vec2(0.5f, 0.5f));
        shader.setFloat("time", options.time);
        shader.setFloat("waveAmplitude", 0.02f);
        shader.setFloat("waveFrequency", 20.0f);
        shader.setFloat("waveSpeed", 5.0f);
    }
    context.draw(*quad_, 0, 6);
    context.endRendering();
    return context.checkErrors("post effect");
}

PostProcessRenderer::~PostProcessRenderer() = default;

NAMESPACE_END
