#pragma once
#include <Base/Constants.h>
#include <RHI/RenderContext.h>
#include <Renderer/RenderGraph/RenderGraphResource.h>
#include <Renderer/RenderFrameOptions.h>
#include <Base/Billboard.h>
#include <Renderer/Surface/Precipitation.h>
#include <Renderer/Surface/SceneVelocityPass.h>
#include <Renderer/Volume/AnalyticFog.h>
#include <Renderer/Shadow/LocalShadow.h>
#include <chrono>
#include <memory>
#include "Renderer/RenderQueue.h"
class RenderGraph;
enum class RenderGraphPassResult;

NAMESPACE_START

class AssetManager;
struct CameraView;
struct ClusterLightGrid;
struct LocalLights;
struct DirectionalShadowCascades;
class DirectionLight;
class Shader;
class Texture2D;
struct RenderFrameInput;
class IBLSystem;
class RenderTarget;
class SceneTextureHierarchy;
class ScreenSpaceReflection;
struct SceneReflectionTerms;
struct ScreenSpaceReflectionMeasurement;
class FroxelFog;
class FroxelTemporalHistory;

struct ScenePassOutput {
    RenderGraphResourceHandle hdr;
    RenderGraphResourceHandle multisampledHdr;
    // 与 hdr 一样是单采样纹理。内建路径 RGB 为自发光，A 为深度测试后透明片元的合成覆盖率。
    RenderGraphResourceHandle emissiveMask;
    RenderGraphResourceHandle singleSampleDepth;
    // 只在本帧能提供软粒子所需的单采样深度时交给 HDR 合成。
    std::shared_ptr<const Billboards> billboards;
    Precipitation precipitation;
    // 雾合成执行后才知道是否成功。状态借用自本帧的 MeshRenderer，仅在图执行期间读取。
    std::optional<AnalyticFog> globalFog;
    const SceneFogStatus* fogStatus = nullptr;
    std::shared_ptr<const RenderQueue> surfaceQueue;
    std::shared_ptr<const ClusterLightGrid> clusterLights;
    RenderGraphResourceHandle opaqueColor;
    RenderGraphResourceHandle normalRoughness;
    SceneVelocityOutputs velocity;
    RenderGraphResourceHandle ambientOcclusion;
    RenderGraphResourceHandle ambientOcclusionHalf;
    ScreenSpaceAoAlgorithm screenSpaceAoAlgorithm = ScreenSpaceAoAlgorithm::Ssao;
    RenderGraphResourceHandle depthHierarchy;
    RenderGraphResourceHandle reflectionTrace;
    RenderGraphResourceHandle reflectedOpaqueColor;
    std::shared_ptr<const ScreenSpaceReflectionMeasurement> reflectionMeasurement;
    RenderGraphResourceHandle integratedFog;
    RenderGraphResourceHandle fogDebug;
};

class MeshRenderer {
public:
    MeshRenderer(RenderContext& renderContext, AssetManager& assetManager);
    ~MeshRenderer();
    // 当场景投影带抖动时，以 stableView 拟合阴影。省略时复用 view。
    ScenePassOutput render(const RenderFrameInput& input, const CameraView& view, RenderGraph& rg,
        const RenderFrameOptions& options, float materialMipBias, const CameraView* stableView = nullptr,
        FroxelTemporalHistory* fogHistory = nullptr, glm::vec2 displayPixelsPerScenePixel = glm::vec2(1.f),
        const CameraView* previousStableView = nullptr);
    void handleUnwrittenScene(const RenderGraph& graph, const ScenePassOutput& output);
    bool resize(int width, int height);
    bool hasValidTarget() const;
    glm::ivec2 targetExtent() const;
    std::uint32_t sceneSamples() const;
    SceneSampleFallback sceneSampleFallback() const { return sampleFallback_; }
    std::size_t sceneAttachmentBytes() const;
    std::size_t shadowAttachmentBytes() const;
    const RenderStats& getRenderStats() const { return *lastRenderStats_; }
    const LocalShadowStats& localShadowStats() const { return localShadowStats_; }
    const LocalLightStats& localLightStats() const { return localLightStats_; }
    bool ambientOcclusionApplied() const { return ambientOcclusionApplied_; }
    bool screenSpaceReflectionApplied() const { return screenSpaceReflectionApplied_; }
    SceneFogStatus sceneFogStatus() const { return sceneFogStatus_; }
    const FroxelFogStats& froxelFogStats() const { return froxelFogStats_; }
    std::uint32_t transparentTransmissionDraws() const { return transparentTransmissionDraws_; }
    std::uint32_t weightedTransparencyDraws() const { return weightedTransparencyDraws_; }
    std::uint32_t transparentFogDraws() const { return transparentFogDraws_; }

private:
    struct ScenePlan;
    struct LocalLightingPlan;
    struct ForwardPass;
    struct ForwardStage;
    struct SurfacePasses;
    SurfacePasses scheduleSurface(RenderGraph& graph, const ScenePlan& scene, const RenderFrameOptions& options,
        const std::shared_ptr<RenderQueue>& queue, const Precipitation& precipitation, const CameraView& view,
        bool multisampled, float materialMipBias, const CameraView* stableView, const CameraView* previousStableView);
    ScenePlan planScene(const RenderFrameInput& input, const CameraView& view, const RenderFrameOptions& options,
        const DirectionLight* mainLight, const RenderQueue& renderQueue, bool hasLocalLights);
    LocalLightingPlan scheduleLocalLighting(RenderGraph& rg, const CameraView& view, const RenderFrameOptions& options,
        const std::shared_ptr<RenderQueue>& renderQueue, LocalLights& localLights, bool wantsLocalAtlas, bool canBuildVolumeClusters);
    void resetFrameStats(const RenderFrameOptions& options);
    std::shared_ptr<RenderQueue> buildRenderQueue(const RenderFrameInput& input, const CameraView& view,
        const RenderFrameOptions& options, bool shadowCasters);

    struct ShadowInput {
        RenderGraphResourceHandle handle;
        std::uint32_t tilesToRender = 0;
    };

    ShadowInput addShadowPass(const DirectionLight* light, const std::optional<glm::mat4>& fittedMatrix,
        const std::shared_ptr<RenderQueue>& queue,
        RenderGraph& graph, glm::mat4& lightSpaceMatrix);
    ShadowInput addCascadeShadowPass(const DirectionalShadowCascades& cascades,
        int tileWidth, int tileHeight, const std::shared_ptr<RenderQueue>& queue, RenderGraph& graph);
    Precipitation addPrecipitationPass(const RenderFrameOptions& options, glm::vec3 eye,
        const std::shared_ptr<RenderQueue>& queue, RenderGraph& graph);
    ShadowInput addLocalShadowPass(const LocalShadowPlan& plan, const std::shared_ptr<RenderQueue>& queue,
        RenderGraph& graph);
    ShadowInput addShadowTiles(const char* resourceName, const char* passName, RenderTarget& target,
        ShadowTileCache& cache, const std::vector<ShadowAtlasTile>& tiles, int columns, glm::ivec2 tileExtent,
        const std::shared_ptr<RenderQueue>& queue, RenderGraph& graph, bool shelter = false);
    bool prepareShadowAtlas(std::unique_ptr<RenderTarget>& atlas, const char* name, int width, int height);
    RenderGraphPassResult renderShadowAtlas(RenderContext& context, FrameBufferInfo& framebuffer, const RenderQueue& queue,
        const std::vector<ShadowAtlasTile>& tiles, int columns, glm::ivec2 tileExtent, bool preserveOtherTiles = false);
    RenderGraphPassResult renderShadowView(RenderContext& context, FrameBufferInfo& framebuffer, const RenderQueue& queue,
        const glm::mat4& clipFromWorld, RenderItemView casters);
    RenderGraphResourceHandle addOpaqueColorSnapshot(RenderGraph& graph, RenderGraphResourceHandle source,
        RenderGraphPassHandle opaquePass, const RenderTarget& sourceTarget);
    // 只在不透明阶段结束、主颜色还未被后续阶段改写时调度。
    void addReflectionPasses(RenderGraph& graph, ScenePassOutput& output, const CameraView& view,
        const std::shared_ptr<const RenderQueue>& queue, const ScreenSpaceReflectionOptions& options,
        float materialMipBias, bool composite, SceneReflectionTerms terms);
    bool addOpaqueReflectionCopy(RenderGraph& graph, RenderGraphResourceHandle source, RenderGraphResourceHandle destination,
        const ColorAttachment& sceneColor);

    // 着色器
    RenderContext& renderContext_;
    AssetManager& assetManager_;
    std::shared_ptr<Shader> defaultLitShader;
    std::shared_ptr<Shader> depthMapShader;

    // 主场景 HDR 目标，在此统一管理附件的所有权和尺寸。
    std::unique_ptr<RenderTarget> sceneTarget_;
    std::unique_ptr<RenderTarget> multisampleTarget_;
    std::uint32_t requestedSamples_ = 1;
    SceneSampleFallback sampleFallback_ = SceneSampleFallback::None;
    bool resolveFailed_ = false;
    RenderTarget& selectSceneTarget(std::uint32_t requestedSamples, SceneSampleFallback constraint);
    std::unique_ptr<RenderTarget> shadowTarget_;
    std::unique_ptr<RenderTarget> shadowCascadeAtlas_;
    std::unique_ptr<RenderTarget> localShadowAtlas_;
    ShadowTileCache directionalShadowCache_;
    ShadowTileCache cascadeShadowCache_;
    ShadowTileCache localShadowCache_;
    ShadowTileCache precipitationCache_;
    std::unique_ptr<RenderTarget> precipitationTarget_;
    LocalShadowStats localShadowStats_;
    LocalLightStats localLightStats_;
    FrameBufferInfo lightDebugFramebuffer_;
    FrameBufferInfo transparentFramebuffer_;
    FrameBufferInfo opaqueReflectionFramebuffer_;
    FrameBufferInfo fogFramebuffer_;
    FrameBufferInfo toonOutlineFramebuffer_;
    std::unique_ptr<Geometry> fullscreenQuad_;
    bool ambientOcclusionApplied_ = false;
    bool screenSpaceReflectionApplied_ = false;
    SceneFogStatus sceneFogStatus_ = SceneFogStatus::Disabled;
    FroxelFogStats froxelFogStats_;
    std::unique_ptr<FroxelFog> froxelFog_;
    std::uint32_t transparentTransmissionDraws_ = 0;
    std::uint32_t weightedTransparencyDraws_ = 0;
    std::uint32_t transparentFogDraws_ = 0;
    std::unique_ptr<SceneTextureHierarchy> sceneDepthHierarchy_;
    std::unique_ptr<ScreenSpaceReflection> screenSpaceReflection_;
    std::shared_ptr<Shader> lightDebugShader;
    std::unique_ptr<Geometry> lightDebugGeometry_;
    void addLightDebugPass(const RenderFrameInput& input, const CameraView& view, RenderGraph& graph,
        RenderTarget& colorTarget, RenderGraphResourceHandle sceneResource, RenderGraphResourceHandle sceneDepth);

    void updateEnvironment(const std::string& hdrPath);
    std::string lastEnvironmentFailure_;
    std::unique_ptr<IBLSystem> iblSystem_;
    std::shared_ptr<RenderStats> lastRenderStats_ = std::make_shared<RenderStats>();
    bool queueReportPending_ = true;
    std::chrono::steady_clock::time_point nextQueueReport_{};

  

    // 立方体
    float cubeVertices[288] = {
        // 背面
        -1.0f, -1.0f, -1.0f,  0.0f,  0.0f, -1.0f, 0.0f, 0.0f, // 左下
         1.0f,  1.0f, -1.0f,  0.0f,  0.0f, -1.0f, 1.0f, 1.0f, // 右上
         1.0f, -1.0f, -1.0f,  0.0f,  0.0f, -1.0f, 1.0f, 0.0f, // 右下
         1.0f,  1.0f, -1.0f,  0.0f,  0.0f, -1.0f, 1.0f, 1.0f, // 右上
        -1.0f, -1.0f, -1.0f,  0.0f,  0.0f, -1.0f, 0.0f, 0.0f, // 左下
        -1.0f,  1.0f, -1.0f,  0.0f,  0.0f, -1.0f, 0.0f, 1.0f, // 左上
        // 正面
        -1.0f, -1.0f,  1.0f,  0.0f,  0.0f,  1.0f, 0.0f, 0.0f, // 左下
         1.0f, -1.0f,  1.0f,  0.0f,  0.0f,  1.0f, 1.0f, 0.0f, // 右下
         1.0f,  1.0f,  1.0f,  0.0f,  0.0f,  1.0f, 1.0f, 1.0f, // 右上
         1.0f,  1.0f,  1.0f,  0.0f,  0.0f,  1.0f, 1.0f, 1.0f, // 右上
        -1.0f,  1.0f,  1.0f,  0.0f,  0.0f,  1.0f, 0.0f, 1.0f, // 左上
        -1.0f, -1.0f,  1.0f,  0.0f,  0.0f,  1.0f, 0.0f, 0.0f, // 左下
        // 左侧面
        -1.0f,  1.0f,  1.0f, -1.0f,  0.0f,  0.0f, 1.0f, 0.0f, // 右上
        -1.0f,  1.0f, -1.0f, -1.0f,  0.0f,  0.0f, 1.0f, 1.0f, // 左上
        -1.0f, -1.0f, -1.0f, -1.0f,  0.0f,  0.0f, 0.0f, 1.0f, // 左下
        -1.0f, -1.0f, -1.0f, -1.0f,  0.0f,  0.0f, 0.0f, 1.0f, // 左下
        -1.0f, -1.0f,  1.0f, -1.0f,  0.0f,  0.0f, 0.0f, 0.0f, // 右下
        -1.0f,  1.0f,  1.0f, -1.0f,  0.0f,  0.0f, 1.0f, 0.0f, // 右上
        // 右侧面
         1.0f,  1.0f,  1.0f,  1.0f,  0.0f,  0.0f, 1.0f, 0.0f, // 左上
         1.0f, -1.0f, -1.0f,  1.0f,  0.0f,  0.0f, 0.0f, 1.0f, // 右下
         1.0f,  1.0f, -1.0f,  1.0f,  0.0f,  0.0f, 1.0f, 1.0f, // 右上
         1.0f, -1.0f, -1.0f,  1.0f,  0.0f,  0.0f, 0.0f, 1.0f, // 右下
         1.0f,  1.0f,  1.0f,  1.0f,  0.0f,  0.0f, 1.0f, 0.0f, // 左上
         1.0f, -1.0f,  1.0f,  1.0f,  0.0f,  0.0f, 0.0f, 0.0f, // 左下
        // 底面
        -1.0f, -1.0f, -1.0f,  0.0f, -1.0f,  0.0f, 0.0f, 1.0f, // 右上
         1.0f, -1.0f, -1.0f,  0.0f, -1.0f,  0.0f, 1.0f, 1.0f, // 左上
         1.0f, -1.0f,  1.0f,  0.0f, -1.0f,  0.0f, 1.0f, 0.0f, // 左下
         1.0f, -1.0f,  1.0f,  0.0f, -1.0f,  0.0f, 1.0f, 0.0f, // 左下
        -1.0f, -1.0f,  1.0f,  0.0f, -1.0f,  0.0f, 0.0f, 0.0f, // 右下
        -1.0f, -1.0f, -1.0f,  0.0f, -1.0f,  0.0f, 0.0f, 1.0f, // 右上
        // 顶面
        -1.0f,  1.0f, -1.0f,  0.0f,  1.0f,  0.0f, 0.0f, 1.0f, // 左上
         1.0f,  1.0f , 1.0f,  0.0f,  1.0f,  0.0f, 1.0f, 0.0f, // 右下
         1.0f,  1.0f, -1.0f,  0.0f,  1.0f,  0.0f, 1.0f, 1.0f, // 右上
         1.0f,  1.0f,  1.0f,  0.0f,  1.0f,  0.0f, 1.0f, 0.0f, // 右下
        -1.0f,  1.0f, -1.0f,  0.0f,  1.0f,  0.0f, 0.0f, 1.0f, // 左上
        -1.0f,  1.0f,  1.0f,  0.0f,  1.0f,  0.0f, 0.0f, 0.0f  // 左下
    };
};

NAMESPACE_END
