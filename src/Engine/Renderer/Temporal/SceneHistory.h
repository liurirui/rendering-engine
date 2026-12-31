#pragma once

#include <Renderer/RenderGraph/RenderGraph.h>
#include <Renderer/RenderTarget.h>
#include "Upscaler.h"
#include <array>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <vector>
#include <optional>

NAMESPACE_START
class ShaderLibrary;
class Material;
class RenderQueue;
struct CameraView;

TemporalUvBounds transparentHistoryBounds(const RenderQueue& queue, const glm::mat4& stableViewProjection, glm::ivec2 extent);

// 内置八相位采样按像素检查运动和同相位变化。多留一槽以读取八帧前的同相位。
struct TemporalPhaseWindow {
    static constexpr unsigned period = 8;
    // 一整轮累计漂移不得超过 1/16 个输出像素，约为原生八相位横向的最小采样间距。
    static constexpr float maxDrift = 1.f / (16.f * period);
    static constexpr unsigned capacity = period + 1;
    std::array<std::unique_ptr<RenderTarget>, capacity> samples;
    // 透明物体没有独立的运动附件。上一帧的只读材质快照用于排除周期性的透明变化。
    std::vector<std::shared_ptr<const Material>> transparentMaterials;
    // 返回静态透明物的屏幕位移上界（输出像素），无法确认时返回无穷大。
    float updateTransparency(const RenderQueue& queue, const CameraView& view, const CameraView& previous, glm::ivec2 extent);
    unsigned next = 0;
    unsigned count = 0;
    void commit(bool written);
};

struct TemporalPhaseInputs {
    RenderGraphResourceHandle current;
    RenderGraphResourceHandle average;
};

struct TemporalReactiveInputs {
    RenderGraphResourceHandle unfiltered;
    TemporalUvBounds current;
    TemporalUvBounds previous;
    // 稳定历史网格的可见透明响应。当前和前帧独立降级到各自的保守边界。
    RenderGraphResourceHandle currentMask;
    RenderGraphResourceHandle previousMask;
    // 保留上一帧已解析的颜色和单层深度。仅静止相机能直接按整数像素累积。
    RenderGraphResourceHandle coverageHistory;
    bool stationaryCamera = false;
    bool slowTransparency = false;
    TemporalPhaseInputs phases;
};

// 每个视口独占一对目标。只有本次捕获和场景 HDR 均已成功发布，才交换读写位置。
struct SceneHistoryTargets {
    std::array<std::unique_ptr<RenderTarget>, 2> targets;
    // 仅有透明物的时域反馈才申请 R8，写侧和反馈共用下标，避免失败帧错配。
    std::array<std::unique_ptr<RenderTarget>, 2> coverage;
    bool hasPreviousCoverage = false;
    unsigned writeIndex = 0;
    bool hasPrevious = false;
    const RenderTarget* previousTarget() const { return hasPrevious ? targets[1 - writeIndex].get() : nullptr; }
    void commit(bool withCoverage = false) {
        writeIndex = 1 - writeIndex;
        hasPrevious = true;
        hasPreviousCoverage = withCoverage;
    }
    RenderTarget* acquireWriteTarget(RenderContext& context, glm::ivec2 extent, bool withFeedback);
};

struct ReprojectionExports {
    // 常规 TAA 只在图内读取中间纹理。显式检查时才延长到本帧发布结束。
    void retainForInspection(RenderGraph& graph);
    RenderGraphExportHandle raw;
    RenderGraphExportHandle depthValidated;
    RenderGraphExportHandle colorClipped;
    RenderGraphResourceHandle clippedInput;
    RenderGraphResourceHandle rawInput;
    RenderGraphResourceHandle validatedInput;
    RenderGraphResourceHandle previousInput;
};

struct TemporalResolveExports {
    RenderGraphExportHandle colorDepth;
    RenderGraphExportHandle feedback;
    RenderGraphResourceHandle resolvedInput;
    RenderGraphResourceHandle feedbackInput;
};

class SceneHistoryCapture {
public:
    // jitterUV 由实际场景网格归一化，extent 是各阶段写入的网格尺寸。
    RenderGraphResourceHandle addForegroundMotion(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
        RenderGraphResourceHandle depth, RenderGraphResourceHandle velocity, RenderGraphResourceHandle validity,
        glm::ivec2 extent, const glm::mat4& projection);
    RenderGraphResourceHandle addPass(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
        SceneHistoryTargets& history, const UpscaleFrameInput& frame, glm::ivec2 extent, const glm::mat4& projection);
    ReprojectionExports addReprojection(RenderGraph& graph, ShaderLibrary& shaders, const Texture2D& previous, RenderGraphResourceHandle current,
        RenderGraphResourceHandle velocity, RenderGraphResourceHandle validity, glm::vec2 jitterUV, bool hasPreviousDepth,
        bool clipColors, bool useForegroundMotion);
    UpscaleOutput addSceneColor(RenderGraph& graph, ShaderLibrary& shaders, RenderGraphResourceHandle resolved,
        const UpscaleFrameInput& frame, glm::ivec2 extent, bool sharpen);
    RenderGraphResourceHandle addVisibleTransparency(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
        SceneHistoryTargets& feedback, RenderGraphResourceHandle emissiveMask, glm::ivec2 extent, glm::vec2 jitterUV);
    RenderGraphResourceHandle addExternalReactiveMask(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
        const UpscaleFrameInput& frame, ReactiveMaskGrid grid);
    TemporalPhaseInputs addPhase(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
        TemporalPhaseWindow& window, RenderGraphResourceHandle current, RenderGraphResourceHandle foreground,
        const UpscaleFrameInput& frame, glm::ivec2 extent, const TemporalReactiveInputs& reactive, bool stableTransparency);
    TemporalResolveExports addResolve(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders, SceneHistoryTargets& targets,
        RenderGraphResourceHandle current, RenderGraphResourceHandle clipped, RenderGraphResourceHandle velocity,
        const RenderTarget* previous, glm::ivec2 extent, const UpscaleFrameInput& frame, std::optional<TemporalReactiveInputs> reactive);
private:
    enum class Filter { DepthTest, ColorClip };
    RenderGraphResourceHandle addFilter(RenderGraph& graph, ShaderLibrary& shaders, Filter filter, RenderGraphResourceHandle history,
        RenderGraphResourceHandle reference, glm::ivec2 extent, glm::vec2 jitterUV, bool useForegroundMotion = false);
    std::unique_ptr<Geometry> quad_;
};

NAMESPACE_END
