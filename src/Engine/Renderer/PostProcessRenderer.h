#pragma once

#include <Base/Constants.h>
#include <Base/Shader.h>
#include <RHI/RenderContext.h>
#include <array>
#include <memory>
class RenderGraph;
NAMESPACE_START
class RenderTarget;
class AssetManager;
class PostProcessRenderer {
public:
    PostProcessRenderer(RenderContext& renderContext, AssetManager& assetManager);
    ~PostProcessRenderer();
    virtual void render(RenderGraph& rg, FrameBufferInfo* sceneFBO, int effectNo);
    void resize(int width, int height);
    unsigned int getTargetColorTextureID(int  attachment,int effectNo );
    float time=0;
private:
    RenderTarget* targetForEffect(int effectNo);

    RenderContext& renderContext_;
    AssetManager& assetManager_;
    //shader
    std::shared_ptr<Shader> HightLightShader;
    std::shared_ptr<Shader> BlurShader;
    std::shared_ptr<Shader> DownSampleShader;
    std::shared_ptr<Shader> UpSampleShader;
    std::shared_ptr<Shader> RadialBlurShader;
    std::shared_ptr<Shader> MotionBlurShader;
    std::shared_ptr<Shader> BloomShader;
    std::shared_ptr<Shader> CartoonShader;
    std::shared_ptr<Shader> RippleShader;

    // Motion Blur 的 A/B 目标是跨帧历史，必须保持持久所有权；其余后处理目标均为
    // 当前 Graph 的 transient 资源，只在完成后以非拥有视图保留给 screen pass。
    static const int bloomLevel = 5;
    RenderTarget* bloomTarget_ = nullptr;
    RenderTarget* radialTarget_ = nullptr;
    std::unique_ptr<RenderTarget> motionTargetA_;
    std::unique_ptr<RenderTarget> motionTargetB_;
    RenderTarget* cartoonTarget_ = nullptr;
    RenderTarget* rippleTarget_ = nullptr;
    RenderTarget* nowTarget_ = nullptr;

    GraphicsPipeline PostProcessRenderer_graphicsPipeline;
    DepthStencilState PostProcessRenderer_depthStencilState;

    Texture2D* bloomTexture = nullptr;
    Texture2D* lastTexture=nullptr;

    bool firstRender = true;
    bool useFramebufferA = true;

    unsigned int VBO = 0, quadVAO = 0;
    float quadVertices[24] = {
        // positions   // texCoords
        -1.0f,  1.0f,  0.0f, 1.0f,
        -1.0f, -1.0f,  0.0f, 0.0f,
         1.0f, -1.0f,  1.0f, 0.0f,

        -1.0f,  1.0f,  0.0f, 1.0f,
         1.0f, -1.0f,  1.0f, 0.0f,
         1.0f,  1.0f,  1.0f, 1.0f
    };
};

NAMESPACE_END
