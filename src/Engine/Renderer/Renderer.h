#pragma once

#include <Base/Constants.h>
#include <Base/Camera.h>
#include <Renderer/DynamicResolution.h>
#include <Renderer/Display/DisplayEffect.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <Renderer/RenderTargetPool.h>
#include <Renderer/RenderFrameInput.h>
#include <Renderer/RenderFrameOptions.h>
#include <Renderer/Temporal/SceneHistory.h>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

NAMESPACE_START

class AssetManager;
class DisplayRenderer;
class FrameGpuTimer;
class GraphProfiler;
class FroxelTemporalHistory;
class MeshRenderer;
class PostProcessRenderer;
class RenderContext;
class Scene;
class Texture2D;
class ViewExposure;
struct ClusterLightGrid;
struct RenderStats;
struct ScenePassOutput;
struct ScreenSpaceReflectionMeasurement;

// 描述稳定相机历史在本帧的可用性，供宿主诊断重投影的起始帧。
enum class ViewHistoryStatus {
    NoOutput, Continuous, FirstFrame, UntrackedWorld, ExplicitReset, GenerationChanged,
    WorldChanged, InputChanged, CameraChanged, TargetChanged, PreviousFrameFailed, ReconstructionChanged, PreviousFrameNotSubmitted
};

enum class UpscalerFallback {
    None, MatchingExtent, HistoryTargetsUnavailable, UntrackedWorld, ReconstructionUnavailable,
    ExternalInputsUnavailable, ExternalInitializationFailed, ExternalDispatchFailed
};

inline const char* upscalerFallbackText(UpscalerFallback reason) {
    switch (reason) {
    case UpscalerFallback::None: return "none";
    case UpscalerFallback::MatchingExtent: return "scene and display sizes match";
    case UpscalerFallback::HistoryTargetsUnavailable: return "display history targets unavailable";
    case UpscalerFallback::UntrackedWorld: return "temporal history requires a world key";
    case UpscalerFallback::ReconstructionUnavailable: return "temporal output unavailable";
    case UpscalerFallback::ExternalInputsUnavailable: return "SDK input or output unavailable";
    case UpscalerFallback::ExternalInitializationFailed: return "SDK context initialization failed";
    case UpscalerFallback::ExternalDispatchFailed: return "SDK dispatch failed";
    }
    return "unknown";
}

struct ViewSamplingHistory {
    glm::vec2 jitterPixels{0.f};
    glm::ivec2 extent{0};
    float displayExposure = DisplayOptions{}.exposure;
};

struct RenderedFrame {
    // Scene 入口的 CPU 提取与前姿态匹配墙钟耗时，单位毫秒，包含在 renderFrame 总时长内。
    double extractionMs = 0.;
    // 选级在剔除前完成。统计参与自动选级的提交项及其中使用简化级的项。
    std::uint32_t lodCandidates = 0, simplifiedItems = 0;
    // 借用的线性 HDR 颜色纹理。TAAU 可发布显示尺寸，有效期到下次渲染、调整尺寸或销毁为止。
    const Texture2D* color = nullptr;
    // 渲染颜色纹理时的相机快照，仅在有颜色输出时有效。
    CameraView view;
    // 借用的线性色调映射结果，有效期与 color 相同。
    const Texture2D* displayColor = nullptr;
    std::uint32_t requestedSceneSamples = 1; // 本帧输入的 MSAA 偏好，独立于面板下一帧的编辑值。
    // 不透明几何光栅化的实际样本数。导出的纹理均为单采样。
    std::uint32_t sceneSamples = 1;
    bool sceneDepthResolved = false; // 不透明几何使用 MSAA，随后整组解析供单采样合成。
    // 常驻场景颜色、泛光遮罩和深度附件的存储估算值。
    std::size_t sceneAttachmentBytes = 0;
    // 请求的采样档位不可用的原因，仅在已发布颜色输出的帧上有效。
    SceneSampleFallback sceneSampleFallback = SceneSampleFallback::None;
    // 实际施加的光栅化偏移。发布的视图保持稳定，供拾取使用。
    glm::vec2 jitterPixels{0.f};
    // 借用期限与 color 相同。红通道为 [0,1] 的设备深度，背景为 1。MSAA 解析后取每像素的代表样本。
    const Texture2D* sceneDepth = nullptr;
    // pixel 从深度附件左下角计数，deviceDepth 来自同一像素。清屏背景没有表面坐标。
    std::optional<glm::vec3> worldPositionFromDepth(glm::ivec2 pixel, float deviceDepth) const;
    // 连续有效帧的稳定相机快照，不含前帧的光栅化抖动。
    std::optional<CameraView> previousStableView;
    // 同一借用期的一对单采样纹理。RG 为当前减前帧的稳定 UV，另一张的红通道为有效标志。
    const Texture2D* sceneVelocity = nullptr;
    const Texture2D* sceneVelocityValidity = nullptr;
    // RG 为八面体编码的世界着色法线，B 为粗糙度，A 为有效位。借用期限与 HDR 相同。
    const Texture2D* sceneNormalRoughness = nullptr;
    ViewHistoryStatus viewHistoryStatus = ViewHistoryStatus::NoOutput;
    // 稳定网格中的场景线性 RGB 与正向视空间深度（背景为零）。借用至下一次提交、调整尺寸或释放该视口。
    const Texture2D* currentSceneHistory = nullptr;
    const Texture2D* previousSceneHistory = nullptr;
    // 稳定像素按速度回查的前帧 RGB 和正向深度。无效位置全零，借用期同 color。
    const Texture2D* reprojectedSceneHistory = nullptr;
    // 与原始重投影同域。前图深度和当前表面的前姿态不一致时四通道均为零。
    const Texture2D* depthValidatedSceneHistory = nullptr;
    // RGB 为当前 3×3 邻域范围内的历史颜色，A 保留通过验证的前深度。
    const Texture2D* colorClippedSceneHistory = nullptr;
    // RGB 为重建的场景颜色，A 为本帧稳定网格深度。反馈附件 R 为历史权重，G 为有效样本数。
    // RGBA16F 反馈附件的 B 为未混合的当前线性亮度，A 为静止像素近期的帧间亮度变化幅度。
    const Texture2D* temporalResolvedHistory = nullptr;
    const Texture2D* temporalFeedback = nullptr;
    // RG 为最近前景的稳定 UV 速度，B 为预期前视深度（无效为零），A 为所选表面的当前正向深度。
    const Texture2D* foregroundMotion = nullptr;
    // 供外部 SDK 消费的场景尺寸遮罩，R 为 [0,1] 响应值。借用期限与 HDR 相同。
    const Texture2D* externalReactiveMask = nullptr;
    bool nativeTaaApplied = false;
    std::optional<ViewSamplingHistory> previousSampling;
    // 实际场景和显示网格尺寸，以物理像素计。displayColor 关闭时仍报告显示网格。
    glm::ivec2 sceneExtent{0};
    glm::ivec2 displayExtent{0};
    UpscalerMode appliedUpscaler = UpscalerMode::Spatial;
    UpscalerMode requestedUpscaler = UpscalerMode::Spatial;
    UpscalerAvailability requestedUpscalerAvailability = UpscalerAvailability::Available;
    // 记录最终实际方式的原因。时域输出失败时优先报告该失败。
    UpscalerFallback upscalerFallback = UpscalerFallback::None;
    DynamicResolutionStatus dynamicResolution;
    SsaaScale requestedSsaa = SsaaScale::Off;
    SsaaScale appliedSsaa = SsaaScale::Off;
    SsaaFilter ssaaFilter = SsaaFilter::Box;
    SsaaFallback ssaaFallback = SsaaFallback::None;
    // 请求档位的规划峰值，未检查预算时为零。
    std::uint64_t ssaaPeakBytes = 0;
    // 本帧局部光图集的瓦片请求、预算和实际写出状态。
    LocalShadowStats localShadows;
    LocalLightStats localLights;
    // 场景尺寸的线性 HDR，包含背景和不透明／遮罩表面及其反射。借用期限与 color 相同。
    const Texture2D* opaqueColor = nullptr;
    // 实际用于环境漫反射的单通道可见度，1 表示无遮挡。借用期限与 color 相同。
    const Texture2D* ambientOcclusion = nullptr;
    // 上采样前的可见度，宽高分别为场景尺寸除以二向上取整。
    const Texture2D* ambientOcclusionHalf = nullptr;
    // 仅成功应用时有值。请求的 GTAO 程序不可用时可降级到 SSAO。
    std::optional<ScreenSpaceAoAlgorithm> appliedScreenSpaceAo;
    // RG 为不透明最近、最远的正向视深（世界单位），空区域为零。借用期限与 color 相同。
    const Texture2D* sceneDepthHierarchy = nullptr;
    // RGBA 的 RGB 为命中位置的线性辐亮度，A 为置信度。无命中时全零，借用期限与 color 相同。
    const Texture2D* screenSpaceReflectionTrace = nullptr;
    // 成功合成了屏幕空间反射。接收面覆盖范围内没有有效命中时保留探针镜面光。
    bool screenSpaceReflectionApplied = false;
    SceneFogStatus sceneFog = SceneFogStatus::Disabled;
    FroxelFogStats froxelFog;
    ExposureStatus exposure = ExposureStatus::Manual;
    // 最终常规显示阶段实际采样的场景调色资源。
    SceneGradeStatus sceneGrade = SceneGradeStatus::Off;
    DepthOfFieldStatus depthOfField = DepthOfFieldStatus::Off;
    bool displayLensApplied = false;
    // 常规显示颜色实际通过畸变、径向色差或裁边缩放后置为真。
    // 此时显示像素与 CameraView 的线性投影不再一一对应。
    bool displayLensRemapsCoordinates = false;
    std::optional<ToneCurve> appliedToneCurve;
    // 已解析视口配置。宿主仍按最终窗口位深判断量化抖动是否可用。
    bool presentationDither = false;
    // 按请求导出景深的正负半径 R（显示像素）和正向视深 G（米）。借用期限与 color 相同。
    const Texture2D* circleOfConfusion = nullptr;
    // 显式请求且显示采样 GPU 曝光状态时，R 是实际倍率（含手动回退），G 为目标 EV，
    // B 为测量 log2 亮度，A 为测光有效标志。A 为零时 R 是手动倍率。借用期限与 color 相同。
    const Texture2D* exposureState = nullptr;
    // 请求导出时借用已合成的三维视锥网格。RGB 是散射辐亮度，A 是透射率。有效期同 color。
    const Texture2D* integratedFogVolume = nullptr;
    // 一张视锥体素的线性显示诊断图。宽高等于瓦片网格，有效期同 color。
    const Texture2D* froxelDebugColor = nullptr;
    // 本帧实际绑定不透明背景的透射绘制数。其余透明绘制沿用普通混合。
    std::uint32_t transparentTransmissionDraws = 0;
    // 成功加权合成的绘制数。不可用时这些材质回退到有序透明。
    std::uint32_t weightedTransparencyDraws = 0;
    std::uint32_t transparentFogDraws = 0;
    // 实际发布的 HDR 图资源名称，用于辨识当前帧的输出阶段。
    std::string hdrResourceName;
};

// 按用途列出部分已分配附件的逻辑字节，均已包含在设备统计内。
struct RendererMemory {
    std::size_t scene = 0, shadows = 0, sceneHistory = 0;
    std::size_t poolInUse = 0, poolIdle = 0;
};

class Renderer {
public:
    RendererMemory memoryStats() const;
    Renderer(RenderContext& renderContext, AssetManager& assetManager);
    ~Renderer();

    // 返回 RenderedFrame::color，尺寸和借用期限与该字段一致。
    const Texture2D* render(Scene& scene, Camera& camera, const RenderFrameOptions& options = {});
    // 可选分析器由宿主在本帧 prepare 后借出，仅本次调用内使用。
    RenderedFrame renderFrame(Scene& scene, const Camera& camera, const RenderFrameOptions& options = {},
        GraphProfiler* profiler = nullptr);
    RenderedFrame renderFrame(const RenderFrameInput& input, const Camera& camera, const RenderFrameOptions& options = {});
    // 接收显示帧缓冲的物理像素尺寸。SSAA 激活时推迟到提交帧、完成预算检查后再调整场景。
    // 相同尺寸时也允许显式重试此前未成功分配的目标。
    void resize(int width, int height);
    // 视口关闭时释放对应的相机、实例、自动曝光历史和诊断计时。过期世代的通知不会清除新视口。
    void releaseViewHistory(RenderViewId viewId);
    // 宿主在设备线程、帧之间更新效果。每个阶段优先级由小到大，同优先级按登记顺序执行。
    bool registerDisplayEffect(DisplayEffect effect);
    bool enableDisplayEffect(std::string_view id, bool enabled);
    bool unregisterDisplayEffect(std::string_view id);

    const RenderStats& getRenderStats() const;
    UpscalerAvailability upscalerAvailability(UpscalerMode mode) const;
    const RenderGraph::Stats& getLastRenderGraphStats() const { return lastRenderGraphStats_; }
    const RenderTargetPool::Stats& getRenderTargetPoolStats() const { return renderTargetPool_.stats(); }
    // 仅读回最近一次有效场景的统计，须先提交该帧。调用可能等待 GPU 完成。
    std::optional<ClusterLightMetrics> readLastClusterLightMetrics();
    // 本次场景已请求测量且提交成功后才返回数值。调用可能等待 GPU 完成。
    std::optional<ScreenSpaceReflectionMetrics> readLastScreenSpaceReflectionMetrics();

private:
    RenderedFrame renderFrame(const RenderFrameInput& input, const Camera& camera,
        RenderFrameOptions options, bool sceneInput, GraphProfiler* profiler = nullptr);
    bool synchronizeTargets(float scale);
    bool updateResolution(RenderFrameOptions& options, RenderedFrame& frame);
    SsaaFallback prepareSsaa(SsaaScale scale, std::uint64_t budget, RenderedFrame& frame);
    std::unique_ptr<RenderTarget> ssaaTarget_;
    std::uint32_t maxSsaaDimension_ = 0;
    SsaaScale appliedSsaa_ = SsaaScale::Off;
    RenderContext& renderContext_;
    AssetManager& assetManager_;
    std::unique_ptr<MeshRenderer> meshRenderer_;
    std::unique_ptr<PostProcessRenderer> postProcessRenderer_;
    std::unique_ptr<DisplayRenderer> displayRenderer_;
    SceneHistoryCapture historyCapture_;
    // Renderer 是跨帧 transient GPU 资源缓存的唯一所有者；每帧 RenderGraph 只借用它。
    RenderTargetPool renderTargetPool_;
    RenderGraph frameGraph_;
    RenderGraph::Stats lastRenderGraphStats_;
    std::weak_ptr<const ClusterLightGrid> lastClusterLights_;
    std::weak_ptr<const ScreenSpaceReflectionMeasurement> lastReflectionMeasurement_;
    glm::ivec2 requestedDisplayExtent_{0};
    glm::ivec2 displayExtent_{0};
    float appliedRenderScale_ = 1.f;
    DynamicResolutionController dynamicResolution_;
    std::unique_ptr<FrameGpuTimer> gpuTimer_;
    bool gpuTimerProbed_ = false;
    struct ScenePose {
        InstanceKey key;
        glm::mat4 world;
        std::weak_ptr<const MeshResource> geometry;
        std::uint64_t motionGeneration;
        std::optional<MeshRange> range;
        std::uint64_t geometryRevision;
        std::shared_ptr<const MeshDeformationFrame> deformation;
        std::size_t selectedLevel = 0;
    };
    class FroxelProfile;
    // 诊断计时按视口槽和世代归属，宿主无需提供场景时域历史键。
    std::map<std::uint64_t, std::unique_ptr<FroxelProfile>> fogProfiles_;
    struct ExposureViewState {
        RenderViewId viewId;
        std::uint64_t worldKey = 0;
        std::uint64_t cameraId = 0;
        bool sceneInput = false;
        std::unique_ptr<ViewExposure> exposure;
    };
    std::map<std::uint64_t, ExposureViewState> viewExposures_;
    struct ViewHistory {
        CameraView view;
        ViewSamplingHistory sampling;
        std::uint64_t worldKey = 0;
        std::uint64_t meshEditRevision = 0;
        RenderViewId viewId;
        bool sceneInput = false;
        UpscalerMode reconstruction = UpscalerMode::Spatial;
        std::unique_ptr<ExternalUpscaler> externalUpscaler;
        std::unique_ptr<Texture2D> externalOutput;
        ExternalUpscaleResult externalResult = ExternalUpscaleResult::InputsUnavailable;
        float timeSeconds = 0.f;
        // 按节点和槽号排序。每帧清掉旧引用，保留连续存储供同一视口复用。
        std::vector<ScenePose> scenePoses;
        const ScenePose* findScenePose(InstanceKey key) const;
        ViewHistoryStatus status = ViewHistoryStatus::FirstFrame;
        std::shared_ptr<const FrameSubmission> submission;
        bool hasSubmittedHistory() const { return !submission || submission->submitted; }
        SceneHistoryTargets gpu;
        TemporalPhaseWindow phases;
        SceneHistoryTargets feedback;
        std::unique_ptr<FroxelTemporalHistory> fogHistory;
        TemporalUvBounds transparentBounds;
        std::size_t nextJitterSample = 0;
        ViewHistoryStatus match(RenderViewId requested, std::uint64_t world, bool fromScene, std::uint64_t cameraId) const;
        void recordScenePoses(const RenderFrameInput& input, bool rememberMotion, const RenderQueue* drawnQueue);
        bool prepareDisplayHistory(RenderContext& context, glm::ivec2 extent);
        RenderGraphResourceHandle addExternalUpscale(RenderGraph& graph, RenderContext& context,
            const UpscaleFrameInput& input, float verticalFovRadians, float clipNear, bool continuousScene);
    };
    // 借用当前视口历史槽中的读目标，写入成功前不得作为下一帧的输入。
    struct PreparedView {
        UpscalerMode reconstruction;
        ViewHistory* history = nullptr;
        const Texture2D* previousCapture = nullptr;
        const RenderTarget* previousFeedback = nullptr;
    };
    PreparedView prepareView(const RenderFrameInput& input, const RenderFrameOptions& options,
        bool sceneInput, RenderedFrame& frame);
    // 只在本次 renderFrame 调用内传递。跨帧持有的资源仍归各视口历史槽所有。
    struct RasterPlan;
    struct TemporalPasses;
    struct DisplayPasses;
    RasterPlan planRaster(const RenderFrameOptions& options, const PreparedView& prepared, RenderedFrame& frame);
    TemporalPasses scheduleTemporal(const ScenePassOutput& scene, const RenderFrameOptions& options,
        const PreparedView& prepared, const RasterPlan& plan, const RenderedFrame& frame, float verticalFov);
    DisplayPasses scheduleDisplay(const ScenePassOutput& scene, const TemporalPasses& temporal,
        const RenderFrameOptions& options, const RenderedFrame& frame, std::uint64_t worldKey, bool sceneInput);
    void publishDisplay(const DisplayPasses& display, const ScenePassOutput& sceneOutput,
        const RenderFrameOptions& options, RenderedFrame& frame);
    void publishTemporal(const TemporalPasses& temporal, const PreparedView& prepared, const RasterPlan& plan,
        const RenderFrameOptions& options, RenderedFrame& frame);
    void commitHistory(const RenderFrameInput& input, const ScenePassOutput& scene, const TemporalPasses& temporal,
        const PreparedView& prepared, const RasterPlan& plan, const RenderFrameOptions& options,
        bool sceneInput, RenderedFrame& frame);
    std::map<std::uint64_t, ViewHistory> viewHistories_;
    // 残影效果只有一对颜色目标，跨视口切换后须从当前颜色重新累积。
    std::optional<RenderViewId> lastMotionView_;
};

NAMESPACE_END
