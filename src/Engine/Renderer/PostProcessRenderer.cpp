#include "PostProcessRenderer.h"
#include <Base/AssetManager.h>
#include <Base/Logger.h>
#include "Base/Shader.h"
#include "Base/Camera.h"
#include "RenderGraph/RenderGraph.h"
#include "RenderTarget.h"
#include <algorithm>
NAMESPACE_START


static void LogOpenGLErrorIfAny(const char* context) {
    // 局部 pass 检查 OpenGL 状态，日志带上下文名称，避免黑屏时只能看到错误码。
    GLenum errorCode = glGetError();
    if (errorCode != GL_NO_ERROR) {
        realtimerenderingengine::Logger::Warn(std::string("OpenGL error in ") + context + ". error=" + std::to_string(errorCode));
    }
}
static std::unique_ptr<RenderTarget> CreateColorTarget(RenderContext& renderContext, const std::string& name,
    int width, int height, const SamplerInfo& sampler, const glm::vec4& clearColor) {
    // 所有屏幕后处理目标都通过同一个工厂构造，避免格式、采样器和清屏参数不一致。
    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = width;
    desc.height = height;
    RenderTargetColorDesc color;
    color.format = TextureFormat::RGBA32F;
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
    color.format = TextureFormat::RGBA32F;
    color.sampler = sampler;
    color.clearColor = glm::vec4(0.0f);
    desc.target.colors.emplace_back(color);
    return desc;
}

PostProcessRenderer::PostProcessRenderer(RenderContext& renderContext, AssetManager& assetManager)
    : renderContext_(renderContext), assetManager_(assetManager) {
	// 后处理目标只保存中间图像；最终 tone mapping 仍由 Example 的屏幕 pass 完成。
	PostProcessRenderer_depthStencilState.depthTest = false;
    PostProcessRenderer_depthStencilState.depthWrite = false;
    //PostProcessRenderer_depthStencilState.depthWrite = false;
    ShaderLibrary& shaders = assetManager_.getShaderLibrary();
    const std::string technique = ShaderLibrary::PostProcessShaderName();
    auto loadPass = [&](const char* variant, const char* fragment) {
        const std::string passTechnique = technique + "/" + variant;
        shaders.registerPass(passTechnique, ShaderPassType::Forward,
            { "resources/shaders/fullscreen.vert", fragment, "" });
        return shaders.getPass(ShaderHandle(passTechnique), ShaderPassType::Forward);
    };
    HightLightShader = loadPass("highlight", "resources/shaders/post_highlight.frag");
    BlurShader = loadPass("blur", "resources/shaders/post_blur.frag");
    DownSampleShader = loadPass("downsample", "resources/shaders/post_downsample.frag");
    UpSampleShader = loadPass("upsample", "resources/shaders/post_upsample.frag");
    BloomShader = loadPass("bloom", "resources/shaders/post_bloom.frag");
    RadialBlurShader = loadPass("radial-blur", "resources/shaders/post_radial_blur.frag");
    MotionBlurShader = loadPass("motion-blur", "resources/shaders/post_motion_blur.frag");
    CartoonShader = loadPass("cartoon", "resources/shaders/post_cartoon.frag");
    RippleShader = loadPass("ripple", "resources/shaders/post_ripple.frag");

    SamplerInfo bloomSampler;
    bloomSampler.mipmapMode = MipmapMode::None;
    bloomSampler.addressMode = SamplerAddressMode::ClampToEdge;
    const int width = renderContext_.windowsWidth;
    const int height = renderContext_.windowsHeight;
    PostProcessRenderer_graphicsPipeline.shader = HightLightShader.get();
    PipelineColorBlendAttachment pipelineColorBlendAttachment;
    pipelineColorBlendAttachment.blendState.enabled = false;
    PostProcessRenderer_graphicsPipeline.rasterizationState.cullMode = CullMode::None;
    PostProcessRenderer_graphicsPipeline.rasterizationState.blendState.attachmentsBlendState.push_back(pipelineColorBlendAttachment);

    motionTargetA_ = CreateColorTarget(renderContext_, "post/motion-a", width, height, bloomSampler, glm::vec4(0.0f));
    motionTargetB_ = CreateColorTarget(renderContext_, "post/motion-b", width, height, bloomSampler, glm::vec4(0.0f));

    //set VAO and VBO
    if (!VBO) {
        VBO = RenderContext::getInstance()->createVertexBuffer(quadVertices, sizeof(quadVertices));
    }
    if (!quadVAO) {
        quadVAO = RenderContext::getInstance()->createVertexArray(VBO);
        RenderContext::getInstance()->setUpVertexBufferLayoutInfo(VBO, quadVAO, 2, 4 * sizeof(float), 0, 0);
        RenderContext::getInstance()->setUpVertexBufferLayoutInfo(VBO, quadVAO, 2, 4 * sizeof(float), 1, 2);
    }

}

void PostProcessRenderer::resize(int width, int height) {
    // Bloom mip 链必须按各自目标尺寸 resize，不能只修改默认 viewport。
    if (width <= 0 || height <= 0) {
        return;
    }

    motionTargetA_->resize(width, height);
    motionTargetB_->resize(width, height);

    firstRender = true;
    useFramebufferA = true;
    nowTarget_ = nullptr;
    bloomTarget_ = nullptr;
    radialTarget_ = nullptr;
    cartoonTarget_ = nullptr;
    rippleTarget_ = nullptr;
    lastTexture = nullptr;
}

void PostProcessRenderer::render(RenderGraph& rg, FrameBufferInfo* sceneFBO, int effectNo) {
    // Bloom 是公共前置 pass；effectNo 决定是否继续追加一个后处理效果。
    ////Bloom
    SamplerInfo bloomSampler;
    bloomSampler.mipmapMode = MipmapMode::None;
    bloomSampler.addressMode = SamplerAddressMode::ClampToEdge;
    const int width = renderContext_.windowsWidth;
    const int height = renderContext_.windowsHeight;
    const RenderGraphTextureDesc bloomDesc = CreateTransientColorDesc("post/bloom", width, height, bloomSampler);
    const RenderGraphTextureDesc highlightDesc = CreateTransientColorDesc("post/highlight", width, height, bloomSampler);
    const RenderGraphResourceHandle bloomTargetHandle = rg.createTransientRenderTarget("post.bloom", bloomDesc);
    const RenderGraphResourceHandle highlightTargetHandle = rg.createTransientRenderTarget("post.highlight", highlightDesc);
    std::array<RenderGraphResourceHandle, bloomLevel> downSampleHandles;
    std::array<RenderGraphResourceHandle, bloomLevel> upSampleHandles;
    for (int i = 0; i < bloomLevel; ++i) {
        const int mipWidth = std::max(1, width / (1 << (i + 1)));
        const int mipHeight = std::max(1, height / (1 << (i + 1)));
        downSampleHandles[i] = rg.createTransientRenderTarget(("post.bloom-down-" + std::to_string(i)).c_str(),
            CreateTransientColorDesc("post/bloom-down-" + std::to_string(i), mipWidth, mipHeight, bloomSampler));
        upSampleHandles[i] = rg.createTransientRenderTarget(("post.bloom-up-" + std::to_string(i)).c_str(),
            CreateTransientColorDesc("post/bloom-up-" + std::to_string(i), mipWidth, mipHeight, bloomSampler));
    }
    const RenderGraphResourceHandle sceneTargetHandle = rg.importExternal("scene.hdr", sceneFBO);
    std::vector<RenderGraphResourceAccess> bloomResources = {
        {sceneTargetHandle, RenderGraphAccess::Read},
        {"scene.bloom", RenderGraphAccess::Read, sceneFBO},
        {highlightTargetHandle, RenderGraphAccess::Write},
        {bloomTargetHandle, RenderGraphAccess::Write}
    };
    for (int i = 0; i < bloomLevel; ++i) {
        bloomResources.emplace_back(downSampleHandles[i], RenderGraphAccess::Write);
        bloomResources.emplace_back(upSampleHandles[i], RenderGraphAccess::Write);
    }
    const char* bloomPassName = "bloomPass";
    rg.addPass(bloomPassName, sceneFBO, std::move(bloomResources),
        [this, sceneFBO, &rg, bloomTargetHandle, highlightTargetHandle, downSampleHandles, upSampleHandles](RenderContext* renderContext) {
        if (!sceneFBO || sceneFBO->colorAttachments.size() < 2 ||
            !sceneFBO->colorAttachments[1].texture) {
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
        renderContext->beginRendering(highLightTarget->framebuffer());
        glViewport(0, 0, highLightTarget->width(), highLightTarget->height());
        renderContext->setDepthStencilState(PostProcessRenderer_depthStencilState);
        renderContext->bindPipeline(PostProcessRenderer_graphicsPipeline);
        HightLightShader.get()->use();
        HightLightShader.get()->setInt("sceneBloomMask", 0);
        renderContext->bindTexture(sceneFBO->colorAttachments[1].texture->id, 0);
        renderContext->bindVertexArray(quadVAO);
        renderContext->drawArrays(0, 6);
        renderContext->endRendering();

        // 逐级降采样提取更大范围的高光，减少全分辨率模糊成本。
        for (int i = 0; i < bloomLevel; i++) {
            RenderTarget* downTargetPtr = rg.getRenderTarget(downSampleHandles[i]);
            if (!downTargetPtr) return;
            RenderTarget& downTarget = *downTargetPtr;
            renderContext->beginRendering(downTarget.framebuffer());
            PostProcessRenderer_graphicsPipeline.shader = DownSampleShader.get();
            glViewport(0, 0, downTarget.width(), downTarget.height());
            renderContext->bindPipeline(PostProcessRenderer_graphicsPipeline);
            DownSampleShader.get()->use();
            glm::vec2 textureSize(1.0f / static_cast<float>(downTarget.width()),
                1.0f / static_cast<float>(downTarget.height()));
            DownSampleShader.get()->setVec2("textureSize", textureSize);
            DownSampleShader.get()->setInt("u_texture", 0);
            if (i == 0) renderContext->bindTexture(highLightTarget->colorTexture()->id, 0);
            else renderContext->bindTexture(rg.getRenderTarget(downSampleHandles[i - 1])->colorTexture()->id, 0);
            renderContext->bindVertexArray(quadVAO);
            renderContext->drawArrays(0, 6);
        }

        // 自底向上合并 mip，恢复到屏幕尺寸附近的柔和 Bloom。
        for (int i = bloomLevel - 2; i >= 0; i--) {
            RenderTarget* upTargetPtr = rg.getRenderTarget(upSampleHandles[i]);
            if (!upTargetPtr) return;
            RenderTarget& upTarget = *upTargetPtr;
            renderContext->beginRendering(upTarget.framebuffer());
            PostProcessRenderer_graphicsPipeline.shader = UpSampleShader.get();
            glViewport(0, 0, upTarget.width(), upTarget.height());
            renderContext->bindPipeline(PostProcessRenderer_graphicsPipeline);
            UpSampleShader.get()->use();
            glm::vec2 textureSize(1.0f / static_cast<float>(upTarget.width()),
                1.0f / static_cast<float>(upTarget.height()));
            UpSampleShader.get()->setVec2("textureSize", textureSize);
            UpSampleShader.get()->setInt("curMipDownSampletexture", 0);
            renderContext->bindTexture(rg.getRenderTarget(downSampleHandles[i])->colorTexture()->id, 0);
            UpSampleShader.get()->setInt("lastMipUpSampletexture", 1);
            if(i == bloomLevel - 2) renderContext->bindTexture(rg.getRenderTarget(downSampleHandles[i + 1])->colorTexture()->id, 1);
            else renderContext->bindTexture(rg.getRenderTarget(upSampleHandles[i + 1])->colorTexture()->id, 1);
            renderContext->bindVertexArray(quadVAO);
            renderContext->drawArrays(0, 6);
        }

        //Calculate the final color
        PostProcessRenderer_graphicsPipeline.shader = BloomShader.get();
        renderContext->beginRendering(bloomTarget->framebuffer());
        glViewport(0, 0, bloomTarget->width(), bloomTarget->height());
        renderContext->bindPipeline(PostProcessRenderer_graphicsPipeline);
        BloomShader.get()->use();
        BloomShader.get()->setInt("scene", 0);
        BloomShader.get()->setInt("bloomBlur", 1);
        renderContext->bindTexture(sceneFBO->colorAttachments[0].texture->id, 0);
        renderContext->bindTexture(rg.getRenderTarget(upSampleHandles[0])->colorTexture()->id, 1);
        renderContext->bindVertexArray(quadVAO);
        renderContext->drawArrays(0, 6);
        bloomTarget_ = bloomTarget;
        bloomTexture = bloomTarget->colorTexture();
        renderContext->endRendering();
        });

    if (effectNo == 1) {
        return;
    }
    
    //Radial Blur
    if (effectNo == 2) {
        PostProcessRenderer_graphicsPipeline.shader = RadialBlurShader.get();
        const char* RadialPassName = "RadialPass";
        const RenderGraphResourceHandle radialTargetHandle = rg.createTransientRenderTarget("post.radial",
            CreateTransientColorDesc("post/radial", width, height, bloomSampler));
        rg.addPass(RadialPassName, bloomTexture,
            { {bloomTargetHandle, RenderGraphAccess::Read}, {radialTargetHandle, RenderGraphAccess::Write} },
            [this, &rg, radialTargetHandle](RenderContext* renderContext) {
        //Radial Blur
        PostProcessRenderer_graphicsPipeline.shader = RadialBlurShader.get();
        RenderTarget* radialTarget = rg.getRenderTarget(radialTargetHandle);
        if (!radialTarget) return;
        renderContext->beginRendering(radialTarget->framebuffer());
        glViewport(0, 0, radialTarget->width(), radialTarget->height());
        renderContext->bindPipeline(PostProcessRenderer_graphicsPipeline);
        LogOpenGLErrorIfAny("post radial after bind pipeline");
        RadialBlurShader.get()->use();
        LogOpenGLErrorIfAny("post radial after use shader");
        RadialBlurShader.get()->setInt("sceneTexture", 0);
        RadialBlurShader.get()->setVec2("center", 0.5f, 0.5f);
        RadialBlurShader.get()->setFloat("strength", 0.3f);
        renderContext->bindTexture(bloomTexture->id, 0);
        renderContext->bindVertexArray(quadVAO);
        renderContext->drawArrays(0, 6);
        renderContext->endRendering();
        radialTarget_ = radialTarget;
        });
        return;
    }

    // Motion Blur 使用 A/B ping-pong 保存上一帧输出，resize 后必须重置历史状态。
    if (effectNo == 3) {
        const char* MotionPassName = "MotionPass";
        PostProcessRenderer_graphicsPipeline.shader = MotionBlurShader.get();
        const RenderGraphResourceHandle motionHistoryHandle = rg.importExternal("post.motion.history", motionTargetA_.get());
        rg.addPass(MotionPassName, bloomTexture,
            { {bloomTargetHandle, RenderGraphAccess::Read}, {motionHistoryHandle, RenderGraphAccess::ReadWrite} },
            [this](RenderContext* renderContext) {
        PostProcessRenderer_graphicsPipeline.shader = MotionBlurShader.get();
        nowTarget_ = useFramebufferA ? motionTargetA_.get() : motionTargetB_.get();
        if (firstRender) {
            lastTexture = bloomTexture;
            firstRender = false;
        }
        else lastTexture = useFramebufferA ? motionTargetB_->colorTexture() : motionTargetA_->colorTexture();
        renderContext->beginRendering(nowTarget_->framebuffer());
        glViewport(0, 0, nowTarget_->width(), nowTarget_->height());
        renderContext->setDepthStencilState(PostProcessRenderer_depthStencilState);
        renderContext->bindPipeline(PostProcessRenderer_graphicsPipeline);
        MotionBlurShader.get()->use();
        LogOpenGLErrorIfAny("post motion after use shader");
        renderContext->bindVertexArray(quadVAO);
        MotionBlurShader.get()->setInt("sceneTexture", 0);
        MotionBlurShader.get()->setInt("lastTexture", 1);
        renderContext->bindTexture(bloomTexture->id, 0);
        renderContext->bindTexture(lastTexture->id, 1);
        renderContext->drawArrays(0, 6);
        renderContext->endRendering();
        useFramebufferA = !useFramebufferA;
        });
        return;
    }


    //Cartoon effect
    if (effectNo == 4) {
        const char* CartoonPassName = "CartoonPass";
        const RenderGraphResourceHandle cartoonTargetHandle = rg.createTransientRenderTarget("post.cartoon",
            CreateTransientColorDesc("post/cartoon", width, height, bloomSampler));
        rg.addPass(CartoonPassName, bloomTexture,
            { {bloomTargetHandle, RenderGraphAccess::Read}, {cartoonTargetHandle, RenderGraphAccess::Write} },
            [this, &rg, cartoonTargetHandle](RenderContext* renderContext) {
        PostProcessRenderer_graphicsPipeline.shader = CartoonShader.get();
        RenderTarget* cartoonTarget = rg.getRenderTarget(cartoonTargetHandle);
        if (!cartoonTarget) return;
        renderContext->beginRendering(cartoonTarget->framebuffer());
        glViewport(0, 0, cartoonTarget->width(), cartoonTarget->height());
        renderContext->bindPipeline(PostProcessRenderer_graphicsPipeline);
        CartoonShader.get()->use();
        LogOpenGLErrorIfAny("post cartoon");
        renderContext->bindVertexArray(quadVAO);
        CartoonShader.get()->setInt("sceneTexture", 0);
        renderContext->bindTexture(bloomTexture->id, 0);
        renderContext->drawArrays(0, 6);
        renderContext->endRendering();
        cartoonTarget_ = cartoonTarget;
        });
        return;
    }

    //Ripple effect
    if (effectNo == 5) {
        const char* RipplePassName = "RipplePass";
        const RenderGraphResourceHandle rippleTargetHandle = rg.createTransientRenderTarget("post.ripple",
            CreateTransientColorDesc("post/ripple", width, height, bloomSampler));
        rg.addPass(RipplePassName, bloomTexture,
            { {bloomTargetHandle, RenderGraphAccess::Read}, {rippleTargetHandle, RenderGraphAccess::Write} },
            [this, &rg, rippleTargetHandle](RenderContext* renderContext) {
        //Radial Blur
        PostProcessRenderer_graphicsPipeline.shader = RippleShader.get();
        RenderTarget* rippleTarget = rg.getRenderTarget(rippleTargetHandle);
        if (!rippleTarget) return;
        renderContext->beginRendering(rippleTarget->framebuffer());
        glViewport(0, 0, rippleTarget->width(), rippleTarget->height());
        renderContext->bindPipeline(PostProcessRenderer_graphicsPipeline);
        LogOpenGLErrorIfAny("post ripple after bind pipeline");
        RippleShader.get()->use();
        LogOpenGLErrorIfAny("post ripple after use shader");
        renderContext->bindVertexArray(quadVAO);
        RippleShader.get()->setVec2("rippleCenter", glm::vec2(0.5f, 0.5f));
        RippleShader.get()->setFloat("time", time);
        RippleShader.get()->setFloat("waveAmplitude", 0.02f);
        RippleShader.get()->setFloat("waveFrequency", 20.0f);
        RippleShader.get()->setFloat("waveSpeed", 5.0f);
        RippleShader.get()->setInt("sceneTexture", 0);
        renderContext->bindTexture(bloomTexture->id, 0);
        renderContext->drawArrays(0, 6);
        renderContext->endRendering();
        rippleTarget_ = rippleTarget;
        });
    }

   
}

RenderTarget* PostProcessRenderer::targetForEffect(int effectNo) {
    switch (effectNo) {
    case 1: return bloomTarget_;
    case 2: return radialTarget_;
    case 3: return nowTarget_ ? nowTarget_ : motionTargetA_.get();
    case 4: return cartoonTarget_;
    case 5: return rippleTarget_;
    default: return nullptr;
    }
}

unsigned int PostProcessRenderer::getTargetColorTextureID(int attachment, int effectNo) {
    RenderTarget* target = targetForEffect(effectNo);
    Texture2D* texture = target ? target->colorTexture(static_cast<size_t>(attachment)) : nullptr;
    return texture ? texture->id : 0;
}

PostProcessRenderer::~PostProcessRenderer() = default;





NAMESPACE_END
