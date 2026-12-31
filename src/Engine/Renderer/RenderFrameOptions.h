#pragma once

#include <Base/Constants.h>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

NAMESPACE_START

enum class PostProcessEffect {
    None,
    RadialBlur,
    Afterimage,
    Ripple = 4, // 项目文件按编号保存，已移除的效果编号不复用。
    ShutterBlur
};

enum class DisplayAntiAliasing { None, FXAA, SMAA };
enum class ToneCurve { Exponential, Filmic };
enum class SmaaView { Final, Edges, Weights };
enum class FxaaQuality { High, Low };
enum class TemporalDebugView { Off, Jitter, Velocity, Reprojection, Rejection, ClipDifference, Weight };
enum class UpscalerMode { Spatial, NativeTaa, Taau, Fsr, Dlss, Xess };

inline const char* upscalerModeText(UpscalerMode mode) {
    switch (mode) {
    case UpscalerMode::Spatial: return "Spatial";
    case UpscalerMode::NativeTaa: return "Native TAA";
    case UpscalerMode::Taau: return "TAAU";
    case UpscalerMode::Fsr: return "FSR";
    case UpscalerMode::Dlss: return "DLSS";
    case UpscalerMode::Xess: return "XeSS";
    }
    return "Unknown";
}

inline bool isExternalUpscaler(UpscalerMode mode) {
    return mode == UpscalerMode::Fsr || mode == UpscalerMode::Dlss || mode == UpscalerMode::Xess;
}

enum class SceneSampleFallback {
    None, InvalidRequest, UnsupportedAttachments, TargetCreationFailed, PreviousResolveFailed,
    Ssaa, NativeTaa, Fog, AmbientOcclusion, Reflection, DepthOfField, ShutterBlur, Billboards
};

inline const char* sceneSampleFallbackText(SceneSampleFallback reason) {
    switch (reason) {
    case SceneSampleFallback::None: return "none";
    case SceneSampleFallback::InvalidRequest: return "invalid sample request";
    case SceneSampleFallback::UnsupportedAttachments: return "unsupported attachment samples";
    case SceneSampleFallback::TargetCreationFailed: return "target creation failed";
    case SceneSampleFallback::PreviousResolveFailed: return "previous resolve failed";
    case SceneSampleFallback::Ssaa: return "SSAA uses 1x";
    case SceneSampleFallback::NativeTaa: return "temporal reconstruction uses 1x";
    case SceneSampleFallback::Fog: return "fog needs single-sample depth";
    case SceneSampleFallback::AmbientOcclusion: return "AO needs single-sample depth";
    case SceneSampleFallback::Reflection: return "SSR needs single-sample depth";
    case SceneSampleFallback::DepthOfField: return "depth of field needs single-sample depth";
    case SceneSampleFallback::Billboards: return "soft billboards need single-sample depth";
    case SceneSampleFallback::ShutterBlur: return "shutter blur needs single-sample motion";
    }
    return "unknown";
}

struct AutoExposureOptions {
    bool enabled = false;
    glm::vec2 includedPercentiles{.02f, .98f};
    glm::vec2 exposureEv{-6.f, 6.f}; // log2(曝光乘数)的下限和上限。
    float brightenSeconds = 1.2f; // 曝光提高与降低各用一条时间常数，单位秒。
    float darkenSeconds = .35f;
};

// 描述显示输出采用的曝光入口。GPU 测光是否有效由 exposureState 的 A 通道给出。
enum class ExposureStatus { Manual, HistogramState, RasterState, Unavailable, DisplayDiagnostic };

inline const char* exposureStatusText(ExposureStatus status) {
    switch (status) {
    case ExposureStatus::Manual: return "manual exposure";
    case ExposureStatus::HistogramState: return "histogram exposure state";
    case ExposureStatus::RasterState: return "raster exposure state";
    case ExposureStatus::Unavailable: return "auto exposure unavailable";
    case ExposureStatus::DisplayDiagnostic: return "display diagnostic";
    }
    return "unknown";
}

enum class SceneGradeStatus { Off, Atlas, Volume, Unavailable };

inline const char* sceneGradeStatusText(SceneGradeStatus status) {
    switch (status) {
    case SceneGradeStatus::Off: return "off";
    case SceneGradeStatus::Atlas: return "2D atlas";
    case SceneGradeStatus::Volume: return "3D LUT";
    case SceneGradeStatus::Unavailable: return "unavailable";
    }
    return "unknown";
}

struct SceneGradeOptions {
    bool enabled = false;
    // 场景线性 Rec.709。白平衡为 RGB 倍率，对比以 .18 为支点，轮组为 RGB 档数。
    glm::vec3 whiteBalance{1.f};
    float contrast = 1.f;
    glm::vec3 shadows{0.f};
    glm::vec3 midtones{0.f};
    glm::vec3 highlights{0.f};

    bool operator!=(const SceneGradeOptions& other) const {
        return enabled != other.enabled || whiteBalance != other.whiteBalance || contrast != other.contrast ||
            shadows != other.shadows || midtones != other.midtones || highlights != other.highlights;
    }
};

struct DisplayLensOptions {
    bool enabled = false;
    float vignette = 0.f; // 显示线性 RGB 的最大衰减比例。
    float vignetteRadius = .65f; // 从图像中心到暗角起点，以像高的一半为单位。
    float distortion = 0.f; // 径向逆映射的一阶系数。
    float chromaticAberration = 0.f; // 以逆映射中心为基准的径向偏移系数。
    float zoom = 1.f; // 中心缩放大于 1 时裁掉边缘。
    float grain = 0.f; // 显示线性 RGB 的颗粒峰值。
};

struct DisplayOptions {
    bool enabled = false;
    float exposure = 1.35f;
    DisplayAntiAliasing antiAliasing = DisplayAntiAliasing::None;
    FxaaQuality fxaaQuality = FxaaQuality::High; // 默认沿用原有八步搜索和混合强度。
    SmaaView smaaView = SmaaView::Final;
    AutoExposureOptions autoExposure;
    bool exportExposureState = false; // 导出已应用的 1×1 GPU 曝光状态供数值诊断。
    SceneGradeOptions grade;
    DisplayLensOptions lens;
    ToneCurve toneCurve = ToneCurve::Exponential;
    float filmicWhitePoint = 11.2f; // 曝光后的线性 HDR 白点，映射到显示白。
    bool dither = false; // 在窗口编码输出前加入与输出位深对应的量化阈值扰动。
    float effectiveExposure() const { return std::isfinite(exposure) ? (std::max)(.001f, exposure) : DisplayOptions{}.exposure; }
    float effectiveFilmicWhite() const {
        return std::isfinite(filmicWhitePoint) ? std::clamp(filmicWhitePoint, .1f, 128.f) : DisplayOptions{}.filmicWhitePoint;
    }
};

enum class BloomSource { EmissiveMask, SceneHighlights };

struct BloomHighlights {
    // 按线性 Rec.709 计算亮度，与曝光无关。软阈值过渡区的半宽与亮度同单位。
    float threshold = 1.0f;
    float knee = 0.5f;
    bool operator==(const BloomHighlights& other) const { return threshold == other.threshold && knee == other.knee; }
};

struct BloomOptions {
    bool enabled = false;
    float intensity = 1.0f;
    BloomSource source = BloomSource::EmissiveMask;
    BloomHighlights highlights;
};

enum class RadialSampleCount { Four = 4, Ten = 10, Sixteen = 16 };

struct RadialPixelFilter {
    bool enabled = false;
    float innerRadiusPx = 0.0f;
    float outerRadiusPx = 0.0f; // 内外半径相等时使用硬边界。
    float maxLengthPx = 48.0f;
    float sourceWeight = 0.5f;
    RadialSampleCount samples = RadialSampleCount::Ten;
};

struct RadialBlurOptions {
    // 归一化视口坐标，左下角为 (0, 0)。
    glm::vec2 centerUV{0.5f, 0.5f};
    // 最远采样点到当前像素的距离，占该像素到中心距离的比例。
    float strength = 0.3f;
    RadialPixelFilter pixelFilter;
};

struct PixelRippleOptions {
    bool enabled = false;
    glm::vec2 centerUV{0.5f, 0.5f}; // 视口原点在左下角。
    float amplitudePx = 4.0f;
    float wavelengthPx = 32.0f;
    float speedPxPerSecond = 64.0f;
    float radiusPx = 96.0f; // 位移在此处衰减为零。
    float startTimeSeconds = 0.0f; // 与 RenderFrameOptions::time 使用同一时钟。
};

struct ShutterBlurOptions {
    float shutterSeconds = 1.f / 120.f;
    // 对称轨迹从中心到任一端点的最大距离，以场景像素计。
    float maxRadiusPx = 24.f;
    // 包含中心样本，按对称采样取 3 到 33 之间的奇数。
    int samples = 17;
    bool enabled() const {
        return std::isfinite(shutterSeconds) && shutterSeconds > 0.f &&
            std::isfinite(maxRadiusPx) && maxRadiusPx > 0.f;
    }
};

// 宿主选择视口槽位，复用槽位时递增 generation，以区分前后两次使用。
struct RenderViewId {
    std::uint64_t slot = 0;
    std::uint64_t generation = 0;

    bool operator==(const RenderViewId& other) const {
        return slot == other.slot && generation == other.generation;
    }
};

struct DynamicResolutionOptions {
    bool enabled = false;
    float minimumScale = .5f;
    float targetGpuMs = 16.67f;
};

struct LocalShadowOptions {
    // 图集以内的瓦片尺寸和预算均为上限。预算为零仍保留局部光照。
    std::uint32_t tileResolution = 256;
    std::uint32_t tileBudget = 12;
};

struct LocalShadowStats {
    std::uint32_t requestedTiles = 0;
    // 本帧供前向阶段使用的瓦片，分为重绘和沿用上次提交的深度内容。
    std::uint32_t renderedTiles = 0;
    std::uint32_t budgetRejectedTiles = 0;
    glm::ivec2 atlasExtent{0};
    std::uint32_t reusedTiles = 0;
};

enum class LocalLightingMode { Automatic, Fixed, Clustered };
enum class LocalLightingFallback { None, EmptyLights, Unsupported, ShaderUnavailable, GridUnavailable, BindingUnavailable };

struct LocalLightingOptions {
    // 自动档仅在旧数组会裁灯时尝试分簇。分簇容量以索引数计，零表示仍统计候选但不保留索引。
    LocalLightingMode mode = LocalLightingMode::Automatic;
    std::uint32_t indexCapacity = 262144;
};

struct ClusterLightMetrics {
    std::uint32_t requestedIndices = 0;
    std::uint32_t writtenIndices = 0;
    std::uint32_t overflowIndices = 0;
    std::uint32_t maxLightsInCluster = 0;
};

struct LocalLightStats {
    // 存在固定数组绘制时，记录数组容纳不下的灯数。旧点光数组保留零强度点光的输入位置。
    std::size_t clippedPointLights = 0;
    std::size_t clippedSpotLights = 0;
    LocalLightingMode requested = LocalLightingMode::Automatic;
    LocalLightingMode applied = LocalLightingMode::Fixed;
    LocalLightingFallback fallback = LocalLightingFallback::None;
    glm::uvec3 clusterDimensions{0};
    std::uint32_t indexCapacity = 0;
    std::size_t fixedDraws = 0;
    std::size_t clusteredDraws = 0;
};

enum class ScreenSpaceAoAlgorithm { Ssao, Gtao };

inline const char* screenSpaceAoAlgorithmText(ScreenSpaceAoAlgorithm algorithm) {
    return algorithm == ScreenSpaceAoAlgorithm::Gtao ? "GTAO" : "SSAO";
}

struct ScreenSpaceAoOptions {
    bool enabled = false;
    float radius = .65f; // 以世界单位计量，与视空间重建使用相同尺度。
    float strength = 1.5f;
    ScreenSpaceAoAlgorithm algorithm = ScreenSpaceAoAlgorithm::Ssao;
};

struct ScreenSpaceReflectionOptions {
    bool exportTrace = false;
    float maxDistance = 12.f; // 射线长度，以世界单位计量。
    float thickness = .12f; // 命中容差，以正向视深的世界单位计量。
    float roughnessLimit = .8f;
    bool enabled = false; // 用命中结果替换不透明 PBR 的环境镜面份额。
    bool measureTrace = false; // 为本次场景提交统计命中与未命中的不透明纹素。

    bool requestsTrace() const {
        return (enabled || exportTrace || measureTrace) && std::isfinite(maxDistance) && maxDistance > 0.f && std::isfinite(thickness) && thickness > 0.f &&
            std::isfinite(roughnessLimit) && roughnessLimit > 0.f;
    }
};

struct ScreenSpaceReflectionMetrics {
    // 仅统计有深度、朝向相机且低于粗糙度上限的不透明场景纹素。
    std::uint32_t hitPixels = 0;  // 追踪置信度大于零。
    std::uint32_t missedPixels = 0; // 中心射线未命中，粗糙表面仍可能使用相邻有效射线。

    std::uint32_t eligiblePixels() const { return hitPixels + missedPixels; }
};

struct AnalyticFogOptions {
    bool enabled = false;
    glm::vec3 color{.42f, .54f, .66f}; // 介质源颜色，采用场景线性 RGB。
    float extinction = .085f; // 参考高度处的消光，单位 m⁻¹。
    float referenceHeight = 0.f; // 世界 Y，高度单位 m。
    float heightFalloff = 0.f; // 高度密度的指数衰减，单位 m⁻¹。零为均匀介质。
    float maxDistance = 32.f; // 从相机沿射线积分的上限，单位 m。
};

enum class SceneFogStatus { Disabled, InvalidSettings, ShadowDebug, Unavailable, Analytic, Froxel };

inline const char* sceneFogStatusText(SceneFogStatus status) {
    switch (status) {
    case SceneFogStatus::Disabled: return "disabled or zero extinction";
    case SceneFogStatus::InvalidSettings: return "invalid settings";
    case SceneFogStatus::ShadowDebug: return "directional shadow debug";
    case SceneFogStatus::Unavailable: return "fog pass unavailable";
    case SceneFogStatus::Analytic: return "analytic fog active";
    case SceneFogStatus::Froxel: return "froxel fog active";
    }
    return "unknown";
}

struct FroxelDirectionalLightingOptions {
    bool enabled = false;
    glm::vec3 scatteringAlbedo{1.f}; // 全局介质的线性 RGB 反照率。局部介质使用自身设置。
    float anisotropy = 0.f; // HG 相函数的 g，限制在 [-.95, .95]。
};

enum class FroxelDirectionalLightingStatus { Disabled, Unavailable, Unshadowed, Shadowed };

inline const char* froxelDirectionalLightingText(FroxelDirectionalLightingStatus status) {
    switch (status) {
    case FroxelDirectionalLightingStatus::Disabled: return "directional lighting disabled";
    case FroxelDirectionalLightingStatus::Unavailable: return "directional lighting unavailable";
    case FroxelDirectionalLightingStatus::Unshadowed: return "directional lighting without shadow";
    case FroxelDirectionalLightingStatus::Shadowed: return "directional lighting with shadow";
    }
    return "unknown";
}

struct FroxelLocalLightingOptions {
    bool enabled = false;
    std::uint32_t maxLightsPerVoxel = 16; // 每采样点按簇灯表顺序选取有贡献的灯。零旁路局部灯。
    glm::vec3 scatteringAlbedo{1.f}; // 全局介质对局部灯的线性 RGB 反照率。
    float anisotropy = 0.f;
    std::uint32_t maxShadowedLightsPerVoxel = 4; // 从有贡献且持有瓦片的灯中选取。零旁路体积阴影采样。
    // 每层沿视线的局部光采样数，限制为 1–8。灯数与阴影灯数上限分别作用于每个采样点。
    std::uint32_t depthSamples = 1;
};

enum class FroxelLocalLightingStatus { Disabled, Unavailable, Clustered, ClusteredShadowed };

inline const char* froxelLocalLightingText(FroxelLocalLightingStatus status) {
    switch (status) {
    case FroxelLocalLightingStatus::Disabled: return "local fog lighting disabled";
    case FroxelLocalLightingStatus::Unavailable: return "local fog light list unavailable";
    case FroxelLocalLightingStatus::Clustered: return "unshadowed clustered fog lighting active";
    case FroxelLocalLightingStatus::ClusteredShadowed: return "clustered fog lighting with local shadow atlas active";
    }
    return "unknown";
}

struct FroxelTemporalOptions {
    bool enabled = false;
    bool jitter = true;
    float feedback = .85f; // 历史源项的基础权重。零关闭历史与子格抖动。
    bool requested() const { return enabled && std::isfinite(feedback) && feedback > 0.f; }
};

enum class FroxelTemporalStatus { Disabled, Unavailable, Seeded, Reprojected };

inline const char* froxelTemporalStatusText(FroxelTemporalStatus status) {
    switch (status) {
    case FroxelTemporalStatus::Disabled: return "fog history disabled";
    case FroxelTemporalStatus::Unavailable: return "fog history unavailable";
    case FroxelTemporalStatus::Seeded: return "fog history seeded";
    case FroxelTemporalStatus::Reprojected: return "fog history reprojected";
    }
    return "unknown";
}

enum class FroxelDebugView { None, Density, Source, Scattering, Transmittance };

struct FroxelFogOptions {
    bool enabled = false; // 注入全局及场景局部介质。体积路径不可用时沿用全局解析雾。
    std::uint32_t tileSize = 8; // SSAA 放大前的场景像素，横纵使用同一瓦片宽度。
    std::uint32_t depthSlices = 64;
    std::uint64_t imageBudgetBytes = 128ull * 1024 * 1024; // 当前视图的介质、累计散射和双历史纹理合计预算。
    bool exportIntegrated = false;
    bool measureGpu = false; // 非阻塞地读取本视图各雾阶段的 GPU 时间。
    FroxelDebugView debugView = FroxelDebugView::None;
    std::uint32_t debugSlice = 16; // 从近到远的零基深度层号，超出范围时取最后一层。
    FroxelDirectionalLightingOptions directionalLighting;
    FroxelLocalLightingOptions localLighting;
    FroxelTemporalOptions temporal;
    // 大于 tileSize 时允许在图像预算内增大瓦片，单位与 tileSize 一致。默认严格使用请求尺寸。
    std::uint32_t budgetTileLimit = 0;
};

enum class FroxelFogFallback { None, ComputeUnavailable, InvalidGrid, ImageBudgetExceeded, Unavailable, ShaderUnavailable, LocalMediumBudgetExceeded };

inline const char* froxelFogFallbackText(FroxelFogFallback reason) {
    switch (reason) {
    case FroxelFogFallback::None: return "none";
    case FroxelFogFallback::ComputeUnavailable: return "3D storage unavailable";
    case FroxelFogFallback::InvalidGrid: return "invalid froxel grid";
    case FroxelFogFallback::ImageBudgetExceeded: return "froxel image budget exceeded";
    case FroxelFogFallback::Unavailable: return "froxel resource or pass unavailable";
    case FroxelFogFallback::ShaderUnavailable: return "compatible froxel shaders unavailable";
    case FroxelFogFallback::LocalMediumBudgetExceeded: return "local fog storage range exceeded";
    }
    return "unknown";
}

enum class FroxelGpuStage { Injection, History, Integration, Composite, Count };

inline const char* froxelGpuStageText(FroxelGpuStage stage) {
    switch (stage) {
    case FroxelGpuStage::Injection: return "Media and light injection";
    case FroxelGpuStage::History: return "Volume history";
    case FroxelGpuStage::Integration: return "Depth integration";
    case FroxelGpuStage::Composite: return "Froxel fog composite";
    default: return "";
    }
}

struct FroxelGpuSample {
    double milliseconds = 0.0;
    std::uint64_t framesAgo = 0; // 同一视图中，从记录到读回之间的帧数。
};

struct FroxelGpuStats {
    bool available = false;
    std::array<std::optional<FroxelGpuSample>, static_cast<std::size_t>(FroxelGpuStage::Count)> stages;
};

struct FroxelFogStats {
    glm::uvec3 extent{0}; // 成功合成时的实际体素尺寸。
    std::uint64_t imageBytes = 0;
    FroxelFogFallback fallback = FroxelFogFallback::None;
    std::uint32_t localMediaCount = 0; // 与视锥相交并上传的局部介质数。
    std::uint32_t localTileReferences = 0; // 各瓦片候选列表的总长度。
    FroxelDirectionalLightingStatus directionalLighting = FroxelDirectionalLightingStatus::Disabled;
    std::uint32_t directionalShadowProjections = 0; // 单区为 1，级联为实际投影数。
    FroxelLocalLightingStatus localLighting = FroxelLocalLightingStatus::Disabled;
    std::uint32_t localShadowProjections = 0; // 本帧体积注入所用图集的有效瓦片数。
    FroxelTemporalStatus temporal = FroxelTemporalStatus::Disabled;
    FroxelGpuStats gpu;
    std::uint32_t tileSize = 0; // 成功合成使用的实际瓦片边长，单位为场景像素。
    std::optional<std::uint32_t> debugSlice; // 成功绘出诊断时的实际切片。
};

enum class DepthOfFieldStatus { Off, Applied, NoSingleSampleDepth, Unavailable };

inline const char* depthOfFieldStatusText(DepthOfFieldStatus status) {
    switch (status) {
    case DepthOfFieldStatus::Off: return "off";
    case DepthOfFieldStatus::Applied: return "half-resolution near/far";
    case DepthOfFieldStatus::NoSingleSampleDepth: return "single-sample depth unavailable";
    case DepthOfFieldStatus::Unavailable: return "unavailable";
    }
    return "unknown";
}

struct DepthOfFieldOptions {
    bool enabled = false;
    float focusMeters = 4.f; // 相机在视轴上的对焦距离，单位为米。
    float fNumber = 2.8f;
    float sensorHeightMm = 24.f; // 配合垂直视场反推焦距，单位为毫米。
    float maxRadiusPixels = 20.f; // 弥散圆的半径上限，以显示像素为单位。
    bool exportCircleOfConfusion = false;
};

enum class VolumeOverride { Inherit, Blend, Bypass };

template<class Options>
struct VolumeSetting {
    VolumeOverride mode = VolumeOverride::Inherit;
    Options settings;
};

struct VolumeFogSettings {
    AnalyticFogOptions analytic;
    bool froxel = false;
    FroxelDirectionalLightingOptions directional;
    bool localLighting = false;
    glm::vec3 localScatteringAlbedo{1.f};
    float localAnisotropy = 0.f;
};

struct VolumeExposureSettings {
    float manual = DisplayOptions{}.exposure;
    AutoExposureOptions automatic;
};

struct VolumeToneSettings {
    ToneCurve curve = ToneCurve::Exponential;
    float filmicWhite = DisplayOptions{}.filmicWhitePoint;
    bool dither = false;
};

struct VolumeProfile {
    std::string name = "Volume";
    bool enabled = true;
    int priority = 0;
    bool global = true;
    glm::vec3 center{0.f}; // 球形范围以世界坐标米为单位。
    float radius = 5.f;
    float falloff = 2.f; // 从完全影响区到外边界的厚度，单位为米。
    float weight = 1.f;

    VolumeSetting<VolumeFogSettings> fog;
    VolumeSetting<VolumeExposureSettings> exposure;
    VolumeSetting<VolumeToneSettings> tone;
    VolumeSetting<SceneGradeOptions> grade;
    VolumeSetting<DepthOfFieldOptions> depthOfField;
    VolumeSetting<DisplayLensOptions> lens;
};

enum class SsaaScale { Off, OneAndHalf, Double };
enum class SsaaFilter { Box, Tent };
enum class SsaaFallback { None, Backend, Dimension, Budget, Shader, Allocation, Resolve };

struct SsaaOptions {
    SsaaScale scale = SsaaScale::Off;
    SsaaFilter filter = SsaaFilter::Box;
    // 内部场景、后处理与显示目标的规划预算，单位字节。与驱动实际驻留量无关。
    std::uint64_t budgetBytes = 2048ull << 20;
};

inline float ssaaFactor(SsaaScale scale) {
    return scale == SsaaScale::Double ? 2.f : scale == SsaaScale::OneAndHalf ? 1.5f : 1.f;
}

// 显示像素覆盖整个内部网格。奇数边在 1.5 倍时独立向上取整，先用宽整数检查上限。
inline glm::ivec2 ssaaExtent(glm::ivec2 display, SsaaScale scale, std::uint32_t maxDimension) {
    const auto axis = [=](int pixels) {
        const auto value = (std::int64_t(pixels) * int(ssaaFactor(scale) * 2) + 1) / 2;
        return value > 0 && value <= maxDimension && value <= 0x7fffffff ? int(value) : 0;
    };
    return {axis(display.x), axis(display.y)};
}

// 视图级光照风格不改写材质资产。专用 Toon 材质保留自己的色阶和面部遮罩。
enum class SceneStyle { Material, Illustrated };

struct SceneStyleSettings {
    SceneStyle mode = SceneStyle::Material;
    float strength = 1.f;
    float softness = .12f; // 受光余弦域内的半过渡宽度。
    glm::vec3 shadowTint{.52f, .74f, 1.f}; // 线性 RGB，调制环境漫反射。
};

// 覆盖量均为 [0, 1]。雨滴遮挡与表面残留互相独立，停雨后仍可保留水坑。
struct SurfaceWeather {
    float wetness = 0.f;
    float puddles = 0.f;
    float snow = 0.f;
    float rippleStrength = 0.f;
    float snowSlopeDegrees = 56.f;
    bool shelterParticles = false;
    std::optional<float> waterHeight; // 室外主水面的世界 Y，岸线以下不积雪。

    bool active() const { return wetness > 0.f || snow > 0.f || puddles > 0.f || shelterParticles; }
};

struct RenderFrameOptions {
    glm::vec4 clearColor{0.0f, 0.0f, 0.0f, 1.0f};
    PostProcessEffect effect = PostProcessEffect::None;
    // 场景提交时刻，以秒计。快门与自动曝光使用同一视口的提交时刻计算帧间隔。
    float time = 0.0f;
    bool debugLightMarkers = false;
    // Scene 入口提取光照时对太阳直射强度的倍率，不修改节点或已提交的 RenderFrameInput。
    float sceneSunScale = 1.f;
    glm::vec2 vegetationWind{.8f, .6f}; // 世界 XZ 平面的相对风力，只影响 Scene 提取的快照。
    SurfaceWeather surfaceWeather;
    float outdoorOvercast = 0.f; // 室外天空与湖面反射共用的阴云覆盖率，范围 [0,1]。
    // 当前视图发生镜头切换或其他不连续变化时设置。
    bool resetMotionHistory = false;
    DisplayOptions display;
    // 场景采样数上限，可取 1、2 或 4。
    std::uint32_t sceneSamples = 1;
    BloomOptions bloom;
    RadialBlurOptions radialBlur;
    PixelRippleOptions pixelRipple;
    RenderViewId viewId; // 默认的槽位和代号兼容原有的单视图调用方。
    // 光栅化图像的亚像素位移，以目标像素为单位，向右和向上为正。
    glm::vec2 jitterPixels{0.f};
    // 请求本帧实际以单采样绘制的场景深度。
    bool exportSceneDepth = false;
    // 请求不透明刚体表面的每帧 UV 位移及其有效性。
    bool exportSceneVelocity = false;
    bool exportNormalRoughness = false;
    // 将单采样场景的颜色和深度记入该视口的稳定网格，需要非零世界键。
    bool captureSceneHistory = false;
    // 开启后由视口连续帧选择零均值的八个抖动位置，取代手动 jitterPixels。
    bool useHaltonJitter = false;
    // 同时请求稳定场景历史与刚体速度，导出按速度查询的前帧颜色和深度。
    bool exportReprojectedHistory = false;
    bool exportDepthValidatedHistory = false;
    bool exportColorClippedHistory = false;
    bool exportTemporalResolve = false;
    // 导出光栅网格中每个 3×3 邻域最近表面的速度、预期前深度和当前深度。
    bool exportForegroundMotion = false;
    TemporalDebugView temporalDebug = TemporalDebugView::Off;
    ShutterBlurOptions shutterBlur;
    // 场景尺寸相对显示尺寸的每轴倍率，范围 (0, 1]。默认与显示同尺寸。
    float renderScale = 1.f;
    SsaaOptions ssaa;
    // NativeTaa 保持场景网格历史；Taau 在低分场景下使用显示网格历史。
    UpscalerMode upscaler = UpscalerMode::Spatial;
    // 动态模式以 renderScale 为上限。默认采用固定倍率。
    DynamicResolutionOptions dynamicResolution;
    LocalShadowOptions localShadows;
    LocalLightingOptions localLighting;
    // 在实际以 1× 绘制时，请求透明和调试绘制前的场景线性 HDR 快照。
    bool exportOpaqueColor = false;
    ScreenSpaceAoOptions screenSpaceAo;
    // 请求当前单采样不透明深度的最近、最远视深层级。需要支持 storage image 的计算后端。
    bool exportDepthHierarchy = false;
    ScreenSpaceReflectionOptions screenSpaceReflection;
    AnalyticFogOptions analyticFog;
    FroxelFogOptions froxelFog;
    DepthOfFieldOptions depthOfField;
    std::vector<VolumeProfile> volumeProfiles;
    // 显示像素。只影响 Scene 中提供了几何误差的静态段和纯蒙皮段，零固定为原始级别。
    float lodErrorPixels = 3.f;
    // 允许相邻且绑定状态一致的不透明刚体合批，关闭时保留逐物绘制。
    bool enableInstancing = true;
    SceneStyleSettings sceneStyle;
    float effectiveRenderScale() const {
        return std::isfinite(renderScale) && renderScale > 0.f ? (std::min)(renderScale, 1.f) : 1.f;
    }
    bool requestsTemporalReconstruction() const { return upscaler != UpscalerMode::Spatial; }
    bool usesShutterBlur() const { return effect == PostProcessEffect::ShutterBlur; }
    bool needsTemporalResolve() const { return exportTemporalResolve || requestsTemporalReconstruction(); }
    bool needsForegroundMotion() const { return exportForegroundMotion || requestsTemporalReconstruction(); }
    bool needsHaltonJitter() const { return useHaltonJitter || requestsTemporalReconstruction(); }
    bool needsColorClippedHistory() const { return exportColorClippedHistory || needsTemporalResolve(); }
    bool needsDepthValidatedHistory() const { return exportDepthValidatedHistory || needsColorClippedHistory(); }
    bool needsReprojectedHistory() const { return exportReprojectedHistory || needsDepthValidatedHistory(); }
    bool needsSceneVelocity() const { return exportSceneVelocity || needsForegroundMotion() || needsReprojectedHistory(); }
};

struct ResolvedPostProcess {
    float bloomIntensity; // 仅在需要调度泛光阶段时为正。
    PostProcessEffect lensEffect;
    RadialBlurOptions radialBlur;
    float time;
    std::optional<BloomHighlights> sceneHighlights;
    PixelRippleOptions pixelRipple;
};

inline ResolvedPostProcess resolvePostProcess(const RenderFrameOptions& options) {
    const float intensity = options.bloom.intensity;
    std::optional<BloomHighlights> highlights;
    if (options.bloom.source == BloomSource::SceneHighlights) {
        highlights = options.bloom.highlights;
        const BloomHighlights defaults;
        highlights->threshold = std::isfinite(highlights->threshold) ? (std::max)(0.0f, highlights->threshold) : defaults.threshold;
        const float knee = std::isfinite(highlights->knee) ? highlights->knee : defaults.knee;
        highlights->knee = std::clamp(knee, 0.0f, highlights->threshold);
    }
    return {options.bloom.enabled && std::isfinite(intensity) && intensity > 0.0f ? intensity : 0.0f,
        options.effect, options.radialBlur, options.time, highlights, options.pixelRipple};
}

NAMESPACE_END
