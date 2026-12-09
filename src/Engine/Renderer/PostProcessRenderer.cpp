#include "PostProcessRenderer.h"
#include <Base/AssetManager.h>
#include <Base/Logger.h>
#include "RenderGraph/RenderGraph.h"
#include "RenderTarget.h"
#include <algorithm>
#include <glad.h>
NAMESPACE_START


static bool CheckPostProcessErrors(const char* context) {
    // 局部 pass 检查 OpenGL 状态，日志带上下文名称，避免黑屏时只能看到错误码。
    bool ok = true;
    for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError()) {
        Logger::Error(std::string("OpenGL error in ") + context + ". error=" + std::to_string(error));
        ok = false;
    }
    return ok;
}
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
	// 后处理目标只保存中间图像；最终 tone mapping 仍由 Example 的屏幕 pass 完成。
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

    //set VAO and VBO
    VBO = renderContext_.createVertexBuffer(quadVertices, sizeof(quadVertices));
    quadVAO = renderContext_.createVertexArray(VBO);
    renderContext_.setUpVertexBufferLayoutInfo(VBO, quadVAO, 2, 4 * sizeof(float), 0, 0);
    renderContext_.setUpVertexBufferLayoutInfo(VBO, quadVAO, 2, 4 * sizeof(float), 1, 2);

}

void PostProcessRenderer::releaseMotionTargets() {
    frameColor_ = nullptr;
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

void PostProcessRenderer::render(RenderGraph& rg, FrameBufferInfo& sceneFBO, const RenderFrameOptions& options) {
    frameColor_ = nullptr;
    const bool hadMotionHistory = motionHistoryValid_;
    motionHistoryValid_ = false;
    if (options.effect == PostProcessEffect::None) return;
    if (sceneFBO.colorAttachments.empty() || !sceneFBO.colorAttachments.front().texture) return;
    const auto* sceneColor = sceneFBO.colorAttachments.front().texture;
    const auto* highlight = getShader(HightLightShader, "highlight");
    const auto* downsample = getShader(DownSampleShader, "downsample");
    const auto* upsample = getShader(UpSampleShader, "upsample");
    const auto* bloom = getShader(BloomShader, "bloom");
    if (!highlight || !downsample || !upsample || !bloom) return;

    // Bloom is the common input for the other post effects.
    SamplerInfo bloomSampler;
    bloomSampler.mipmapMode = MipmapMode::None;
    bloomSampler.addressMode = SamplerAddressMode::ClampToEdge;
    const int width = sceneColor->width();
    const int height = sceneColor->height();
    const RenderGraphTextureDesc bloomDesc = CreateTransientColorDesc("post/bloom", width, height, bloomSampler);
    const RenderGraphTextureDesc highlightDesc = CreateTransientColorDesc("post/highlight", width, height, bloomSampler);
    const RenderGraphResourceHandle bloomTargetHandle = rg.createTransientRenderTarget("post.bloom", bloomDesc);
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
    const RenderGraphResourceHandle sceneTargetHandle = rg.importExternal("scene.hdr", &sceneFBO);
    std::vector<RenderGraphResourceAccess> bloomResources = {
        {sceneTargetHandle, RenderGraphAccess::Read},
        {highlightTargetHandle, RenderGraphAccess::Write},
        {bloomTargetHandle, RenderGraphAccess::Write}
    };
    for (int i = 0; i < bloomLevel; ++i) {
        bloomResources.emplace_back(downSampleHandles[i], RenderGraphAccess::Write);
    }
    for (const auto upSample : upSampleHandles) {
        bloomResources.emplace_back(upSample, RenderGraphAccess::Write);
    }
    const char* bloomPassName = "bloomPass";
    rg.addPass(bloomPassName, &sceneFBO, std::move(bloomResources),
        [this, &sceneFBO, &rg, sceneTargetHandle, bloomTargetHandle, highlightTargetHandle, downSampleHandles, upSampleHandles](RenderContext* renderContext) {
        if (!rg.wasWritten(sceneTargetHandle)) return;
        if (sceneFBO.colorAttachments.size() < 2 || !sceneFBO.colorAttachments[0].texture ||
            !sceneFBO.colorAttachments[1].texture) {
            Logger::Error("Bloom pass skipped: scene bloom mask attachment is missing.");
            return;
        }
        RenderTarget* bloomTarget = rg.getRenderTarget(bloomTargetHandle);
        if (!bloomTarget) {
            Logger::Error("Bloom pass skipped: transient bloom target was not allocated.");
            return;
        }
        RenderTarget* highLightTarget = rg.getRenderTarget(highlightTargetHandle);
        if (!highLightTarget) {
            Logger::Error("Bloom pass skipped: transient highlight target was not allocated.");
            return;
        }
        //get high light
        PostProcessRenderer_graphicsPipeline.shader = HightLightShader.get();
        if (!renderContext->beginRendering(highLightTarget->framebuffer())) return;
        glViewport(0, 0, highLightTarget->width(), highLightTarget->height());
        renderContext->setDepthStencilState(PostProcessRenderer_depthStencilState);
        renderContext->bindPipeline(PostProcessRenderer_graphicsPipeline);
        HightLightShader.get()->use();
        HightLightShader.get()->setInt("sceneBloomMask", 0);
        renderContext->bindTexture2D(0, sceneFBO.colorAttachments[1].texture);
        renderContext->bindVertexArray(quadVAO);
        renderContext->drawArrays(0, 6);
        renderContext->endRendering();

        // 逐级降采样提取更大范围的高光，减少全分辨率模糊成本。
        for (int i = 0; i < bloomLevel; i++) {
            RenderTarget* downTargetPtr = rg.getRenderTarget(downSampleHandles[i]);
            if (!downTargetPtr) return;
            RenderTarget& downTarget = *downTargetPtr;
            if (!renderContext->beginRendering(downTarget.framebuffer())) return;
            PostProcessRenderer_graphicsPipeline.shader = DownSampleShader.get();
            glViewport(0, 0, downTarget.width(), downTarget.height());
            renderContext->bindPipeline(PostProcessRenderer_graphicsPipeline);
            DownSampleShader.get()->use();
            glm::vec2 textureSize(1.0f / static_cast<float>(downTarget.width()),
                1.0f / static_cast<float>(downTarget.height()));
            DownSampleShader.get()->setVec2("textureSize", textureSize);
            DownSampleShader.get()->setInt("u_texture", 0);
            if (i == 0) renderContext->bindTexture2D(0, highLightTarget->colorTexture());
            else renderContext->bindTexture2D(0, rg.getRenderTarget(downSampleHandles[i - 1])->colorTexture());
            renderContext->bindVertexArray(quadVAO);
            renderContext->drawArrays(0, 6);
            renderContext->endRendering();
        }

        // 自底向上合并 mip，恢复到屏幕尺寸附近的柔和 Bloom。
        for (int i = bloomLevel - 2; i >= 0; i--) {
            RenderTarget* upTargetPtr = rg.getRenderTarget(upSampleHandles[i]);
            if (!upTargetPtr) return;
            RenderTarget& upTarget = *upTargetPtr;
            if (!renderContext->beginRendering(upTarget.framebuffer())) return;
            PostProcessRenderer_graphicsPipeline.shader = UpSampleShader.get();
            glViewport(0, 0, upTarget.width(), upTarget.height());
            renderContext->bindPipeline(PostProcessRenderer_graphicsPipeline);
            UpSampleShader.get()->use();
            glm::vec2 textureSize(1.0f / static_cast<float>(upTarget.width()),
                1.0f / static_cast<float>(upTarget.height()));
            UpSampleShader.get()->setVec2("textureSize", textureSize);
            UpSampleShader.get()->setInt("curMipDownSampletexture", 0);
            renderContext->bindTexture2D(0, rg.getRenderTarget(downSampleHandles[i])->colorTexture());
            UpSampleShader.get()->setInt("lastMipUpSampletexture", 1);
            if(i == bloomLevel - 2) renderContext->bindTexture2D(1, rg.getRenderTarget(downSampleHandles[i + 1])->colorTexture());
            else renderContext->bindTexture2D(1, rg.getRenderTarget(upSampleHandles[i + 1])->colorTexture());
            renderContext->bindVertexArray(quadVAO);
            renderContext->drawArrays(0, 6);
            renderContext->endRendering();
        }

        //Calculate the final color
        PostProcessRenderer_graphicsPipeline.shader = BloomShader.get();
        if (!renderContext->beginRendering(bloomTarget->framebuffer())) return;
        glViewport(0, 0, bloomTarget->width(), bloomTarget->height());
        renderContext->bindPipeline(PostProcessRenderer_graphicsPipeline);
        BloomShader.get()->use();
        BloomShader.get()->setInt("scene", 0);
        BloomShader.get()->setInt("bloomBlur", 1);
        renderContext->bindTexture2D(0, sceneFBO.colorAttachments[0].texture);
        renderContext->bindTexture2D(1, rg.getRenderTarget(upSampleHandles[0])->colorTexture());
        renderContext->bindVertexArray(quadVAO);
        renderContext->drawArrays(0, 6);
        renderContext->endRendering();
        if (CheckPostProcessErrors("bloom")) {
            frameColor_ = bloomTarget->colorTexture();
        }
        });

    const EffectPass pass = effectPass(options.effect);
    if (!pass.shader) return;

    if (options.effect == PostProcessEffect::MotionBlur) {
        const bool hasMatchingTargets = motionTargetA_ &&
            motionTargetA_->width() == width && motionTargetA_->height() == height;
        if (!hasMatchingTargets && !allocateMotionTargets(width, height)) return;
        const bool useMotionHistory = hasMatchingTargets && hadMotionHistory;
        auto* target = motionWriteA_ ? motionTargetA_.get() : motionTargetB_.get();
        auto* history = motionWriteA_ ? motionTargetB_.get() : motionTargetA_.get();
        const auto output = rg.importRenderTarget("post.motion.output", *target);
        std::vector<RenderGraphResourceAccess> resources{
            {bloomTargetHandle, RenderGraphAccess::Read}, {output, RenderGraphAccess::Write}};
        if (useMotionHistory) {
            const auto input = rg.importRenderTarget("post.motion.history", *history);
            resources.emplace_back(input, RenderGraphAccess::Read);
        }
        rg.addPass(pass.name, target, std::move(resources),
            [this, target, history, useMotionHistory, pass, options](RenderContext* context) {
                if (!frameColor_) return;
                const auto* previous = useMotionHistory ? history->colorTexture() : frameColor_;
                if (drawEffect(*context, *target, *pass.shader, options, previous)) {
                    frameColor_ = target->colorTexture();
                    motionHistoryValid_ = true;
                    motionWriteA_ = !motionWriteA_;
                }
            });
        return;
    }

    const auto output = rg.createTransientRenderTarget(pass.name,
        CreateTransientColorDesc(pass.name, width, height, bloomSampler));
    rg.addPass(pass.name, &sceneFBO,
        {{bloomTargetHandle, RenderGraphAccess::Read}, {output, RenderGraphAccess::Write}},
        [this, &rg, output, pass, options](RenderContext* context) {
            auto* target = rg.getRenderTarget(output);
            if (frameColor_ && target && drawEffect(*context, *target, *pass.shader, options)) {
                frameColor_ = target->colorTexture();
            }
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
    case PostProcessEffect::MotionBlur: pass.name = "post.motion"; pass.shader = getShader(MotionBlurShader, "motion-blur"); break;
    case PostProcessEffect::Cartoon: pass.name = "post.cartoon"; pass.shader = getShader(CartoonShader, "cartoon"); break;
    case PostProcessEffect::Ripple: pass.name = "post.ripple"; pass.shader = getShader(RippleShader, "ripple"); break;
    default: break;
    }
    return pass;
}

bool PostProcessRenderer::drawEffect(RenderContext& context, RenderTarget& target, Shader& shader,
    const RenderFrameOptions& options, const Texture2D* previous) {
    PostProcessRenderer_graphicsPipeline.shader = &shader;
    if (!context.beginRendering(target.framebuffer())) return false;
    glViewport(0, 0, target.width(), target.height());
    context.setDepthStencilState(PostProcessRenderer_depthStencilState);
    context.bindPipeline(PostProcessRenderer_graphicsPipeline);
    shader.use();
    shader.setInt("sceneTexture", 0);
    context.bindTexture2D(0, frameColor_);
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
    context.bindVertexArray(quadVAO);
    context.drawArrays(0, 6);
    context.endRendering();
    return CheckPostProcessErrors("post effect");
}

PostProcessRenderer::~PostProcessRenderer() {
    if (quadVAO) renderContext_.deleteVertexArray(quadVAO);
    if (VBO) renderContext_.deleteVertexBuffer(VBO);
}

NAMESPACE_END
