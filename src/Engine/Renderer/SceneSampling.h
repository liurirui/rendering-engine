#pragma once

#include "RenderFrameOptions.h"
#include <RHI/Texture2D.h>

NAMESPACE_START

// 只传入经过场景内容、有效参数和设备能力筛选的效果。诊断导出不主动改变几何覆盖。
struct SceneDepthNeeds {
    bool fog = false;
    bool ambientOcclusion = false;
    bool reflections = false;
    bool billboards = false;

    SceneSampleFallback firstConsumer(const RenderFrameOptions& options) const {
        if (fog) return SceneSampleFallback::Fog;
        if (ambientOcclusion) return SceneSampleFallback::AmbientOcclusion;
        if (reflections) return SceneSampleFallback::Reflection;
        if (options.depthOfField.enabled && options.depthOfField.maxRadiusPixels > .5f)
            return SceneSampleFallback::DepthOfField;
        if (options.usesShutterBlur() && options.shutterBlur.enabled() && !options.needsHaltonJitter() &&
            options.jitterPixels == glm::vec2(0.f)) return SceneSampleFallback::ShutterBlur;
        if (billboards) return SceneSampleFallback::Billboards;
        return SceneSampleFallback::None;
    }
};

enum class SceneResolve { None, AfterOpaque, AfterScene };

struct SceneSampling {
    SceneSampleFallback constraint = SceneSampleFallback::None;
    bool canResolveDepth = false;
    bool requiresDepth = false;

    // 目标分配可能降档。只有实际取得多采样附件时才安排解析。
    // 仅折射或加权透明需要背景时，缺少深度解析的设备保留多采样并走有序透明。
    SceneResolve resolve(bool multisampled, bool needsBackground) const {
        if (!multisampled) return SceneResolve::None;
        if (canResolveDepth && (requiresDepth || needsBackground)) return SceneResolve::AfterOpaque;
        return SceneResolve::AfterScene;
    }
};

inline SceneSampling planSceneSampling(const RenderFrameOptions& options, const SceneDepthNeeds& needs,
    bool canResolveDepth) {
    const auto consumer = needs.firstConsumer(options);
    SceneSampling plan{SceneSampleFallback::None, canResolveDepth, consumer != SceneSampleFallback::None};
    if (!validAttachmentSamples(options.sceneSamples)) plan.constraint = SceneSampleFallback::InvalidRequest;
    else if (options.sceneSamples == 1) return plan;
    else if (options.ssaa.scale != SsaaScale::Off) plan.constraint = SceneSampleFallback::Ssaa;
    else if (options.requestsTemporalReconstruction()) plan.constraint = SceneSampleFallback::NativeTaa;
    else if (!canResolveDepth) plan.constraint = consumer;
    return plan;
}

NAMESPACE_END
