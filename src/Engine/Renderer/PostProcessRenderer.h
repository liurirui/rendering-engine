#pragma once

#include <Base/Constants.h>
#include <RHI/Shader.h>
#include <RHI/RenderContext.h>
#include <Renderer/RenderFrameOptions.h>
#include "FrameColorCandidates.h"
#include "PostProcess/DepthOfField.h"
#include <chrono>
#include <memory>
class RenderGraph;
NAMESPACE_START
class RenderTarget;
class AssetManager;
class ShaderLibrary;
struct ScenePassOutput;
struct UpscaleOutput;

struct ShutterBlurInputs {
    RenderGraphResourceHandle velocity;
    RenderGraphResourceHandle validity;
    glm::vec2 projectionZ;
    // UV 原点在左下角。空范围以最小值大于最大值表示。
    glm::vec4 transparentBounds;
    float shutterOverFrameTime;
    glm::vec2 pixelsPerDisplay{1.f};
};
class PostProcessRenderer {
public:
    PostProcessRenderer(RenderContext& renderContext, AssetManager& assetManager);
    ~PostProcessRenderer();
    FrameColorCandidates render(RenderGraph& graph, const ScenePassOutput& scene, const RenderFrameOptions& options,
        const UpscaleOutput& reconstruction, glm::vec2 jitterUV,
        const std::optional<ShutterBlurInputs>& shutter, FrameColorCoordinates* coordinates, glm::ivec2 ssaaDisplay);
    DepthOfFieldOutput addDepthOfField(RenderGraph& graph, const FrameColorCandidates& hdr,
        RenderGraphResourceHandle depth, const FrameColorCoordinates& coordinates,
        glm::ivec2 lensExtent, glm::ivec2 displayExtent, glm::vec2 jitterUV, const CameraView& camera, const DepthOfFieldOptions& settings);
    bool prepareSsaa();
    RenderGraphResourceHandle resolveSsaa(RenderGraph& graph, const FrameColorCandidates& inputs,
        RenderTarget& target, SsaaFilter filter);
    void releaseMotionTargets();
    void invalidateMotionHistory() { motionHistoryValid_ = false; }

private:
    struct EffectPass {
        const char* name = nullptr;
        Shader* shader = nullptr;
    };
    EffectPass effectPass(PostProcessEffect effect);
    RenderGraphResourceHandle addBloomPasses(RenderGraph& graph, const ScenePassOutput& scene, int width, int height, glm::ivec2 pyramid,
        const SamplerInfo& sampler, const ResolvedPostProcess& settings, const FrameColorCandidates& reconstructions, glm::vec2 jitterUV,
        FrameColorCoordinates* coordinates);
    void addShutterBlur(RenderGraph& graph, FrameColorCandidates& outputs, const ScenePassOutput& scene,
        const ShutterBlurInputs& inputs, const ShutterBlurOptions& options, int width, int height, const SamplerInfo& sampler,
        FrameColorCoordinates* coordinates);
    Shader* getShader(std::shared_ptr<Shader>& cached, const char* variant);
    bool allocateMotionTargets(int width, int height);
    RenderGraphPassResult drawEffect(RenderContext& context, RenderTarget& target, Shader& shader,
        const ResolvedPostProcess& settings, const Texture2D& input, glm::ivec2 sceneExtent,
        const Texture2D* previous = nullptr);

    RenderContext& renderContext_;
    ShaderLibrary& shaders_;
    // 着色器
    std::shared_ptr<Shader> ssaaShader_;
    std::shared_ptr<Shader> ssaaBloomShader_;
    std::shared_ptr<Shader> DownSampleShader;
    std::shared_ptr<Shader> sceneHighlightsShader_;
    std::shared_ptr<Shader> UpSampleShader;
    std::shared_ptr<Shader> RadialBlurShader;
    std::shared_ptr<Shader> afterimageShader_;
    std::shared_ptr<Shader> shutterBlurShader_;
    std::shared_ptr<Shader> BloomShader;
    std::shared_ptr<Shader> CartoonShader;
    std::shared_ptr<Shader> RippleShader;

    // Afterimage 的 A/B 目标保存跨帧历史，必须保持持久所有权；其余后处理目标均为
    // 当前 Graph 的 transient 资源。
    std::unique_ptr<RenderTarget> motionTargetA_;
    std::unique_ptr<RenderTarget> motionTargetB_;
    std::chrono::steady_clock::time_point retryMotionTargetsAt_ = (std::chrono::steady_clock::time_point::min)();

    GraphicsPipeline PostProcessRenderer_graphicsPipeline;
    DepthStencilState PostProcessRenderer_depthStencilState;

    bool motionHistoryValid_ = false;
    bool motionWriteA_ = true;
    float motionBloomIntensity_ = 0.0f;
    std::optional<BloomHighlights> motionSceneHighlights_;

    std::unique_ptr<Geometry> quad_;
};

NAMESPACE_END
