#pragma once

#include <Base/Constants.h>
#include "Billboard.h"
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
        const CameraView& view, const UpscaleOutput& reconstruction, glm::vec2 jitterUV,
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
    std::unique_ptr<Geometry> billboardQuad_;
    RenderGraphFramebufferViews addBillboards(RenderGraph& graph, const std::shared_ptr<const Billboards>& sprites,
        const CameraView& view, const FrameColorCandidates& inputs, RenderGraphResourceHandle depth,
        RenderGraphResourceHandle emission, glm::ivec2 extent, glm::vec2 rasterOffset);

    struct EffectPass {
        const char* name = nullptr;
        Shader* shader = nullptr;
    };
    void bindPipeline(RenderContext& context, Shader& shader);
    EffectPass effectPass(PostProcessEffect effect);
    RenderGraphResourceHandle addBloomPasses(RenderGraph& graph, RenderGraphResourceHandle hdr,
        RenderGraphResourceHandle emission, int width, int height, glm::ivec2 pyramid,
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
    std::shared_ptr<Shader> ssaaShader_;
    std::shared_ptr<Shader> ssaaBloomShader_;
    std::shared_ptr<Shader> downsampleShader_;
    std::shared_ptr<Shader> sceneHighlightsShader_;
    std::shared_ptr<Shader> upsampleShader_;
    std::shared_ptr<Shader> radialBlurShader_;
    std::shared_ptr<Shader> afterimageShader_;
    std::shared_ptr<Shader> shutterBlurShader_;
    std::shared_ptr<Shader> bloomShader_;
    std::shared_ptr<Shader> rippleShader_;

    // 残影的 A/B 目标跨帧保存历史，只在写入成功后交换读写角色。
    std::unique_ptr<RenderTarget> motionTargetA_;
    std::unique_ptr<RenderTarget> motionTargetB_;
    std::chrono::steady_clock::time_point retryMotionTargetsAt_ = (std::chrono::steady_clock::time_point::min)();

    GraphicsPipeline pipeline_;
    DepthStencilState depthStencil_;

    bool motionHistoryValid_ = false;
    bool motionWriteA_ = true;
    float motionBloomIntensity_ = 0.0f;
    std::optional<BloomHighlights> motionSceneHighlights_;

    std::unique_ptr<Geometry> quad_;
};

NAMESPACE_END
