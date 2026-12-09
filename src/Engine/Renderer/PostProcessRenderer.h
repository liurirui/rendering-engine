#pragma once

#include <Base/Constants.h>
#include <RHI/Shader.h>
#include <RHI/RenderContext.h>
#include <Renderer/RenderFrameOptions.h>
#include <array>
#include <chrono>
#include <memory>
class RenderGraph;
NAMESPACE_START
class RenderTarget;
class AssetManager;
class ShaderLibrary;
class PostProcessRenderer {
public:
    PostProcessRenderer(RenderContext& renderContext, AssetManager& assetManager);
    ~PostProcessRenderer();
    void render(RenderGraph& graph, FrameBufferInfo& sceneFBO, const RenderFrameOptions& options);
    void releaseMotionTargets();
    void invalidateMotionHistory() { motionHistoryValid_ = false; }
    const Texture2D* frameColor() const { return frameColor_; }

private:
    struct EffectPass {
        const char* name = nullptr;
        Shader* shader = nullptr;
    };
    EffectPass effectPass(PostProcessEffect effect);
    Shader* getShader(std::shared_ptr<Shader>& cached, const char* variant);
    bool allocateMotionTargets(int width, int height);
    bool drawEffect(RenderContext& context, RenderTarget& target, Shader& shader,
        const RenderFrameOptions& options, const Texture2D* previous = nullptr);

    RenderContext& renderContext_;
    ShaderLibrary& shaders_;
    //shader
    std::shared_ptr<Shader> HightLightShader;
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
    std::unique_ptr<RenderTarget> motionTargetA_;
    std::unique_ptr<RenderTarget> motionTargetB_;
    std::chrono::steady_clock::time_point retryMotionTargetsAt_ = (std::chrono::steady_clock::time_point::min)();

    GraphicsPipeline PostProcessRenderer_graphicsPipeline;
    DepthStencilState PostProcessRenderer_depthStencilState;

    const Texture2D* frameColor_ = nullptr;
    bool motionHistoryValid_ = false;
    bool motionWriteA_ = true;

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
