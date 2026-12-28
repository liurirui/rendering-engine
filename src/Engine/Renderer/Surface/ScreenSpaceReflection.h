#pragma once
#include "Precipitation.h"

#include "SceneTextureHierarchy.h"
#include <Base/Camera.h>
#include <Renderer/RenderFrameOptions.h>

NAMESPACE_START

class IBLSystem;
class RenderQueue;

struct ScreenSpaceReflectionMeasurement;

std::optional<ScreenSpaceReflectionMetrics> readScreenSpaceReflectionMeasurement(RenderContext& context,
    const ScreenSpaceReflectionMeasurement& measurement);

struct SceneReflectionTerms {
    // 两项都包含材质 AO，使用与前向不透明照明相同的镜面响应。
    RenderGraphResourceHandle probeSpecular;
    RenderGraphResourceHandle response;
    RenderGraphResourceHandle normalRoughness; // 仅合并绘制时有效。
};

SceneReflectionTerms addSceneReflectionTermsPass(RenderGraph& graph, ShaderLibrary& shaders,
    std::shared_ptr<const RenderQueue> queue, glm::ivec2 extent, const CameraView& rasterView,
    float materialMipBias, const IBLSystem* ibl, const Precipitation& precipitation, bool includeNormals);

class ScreenSpaceReflection {
public:
    RenderGraphResourceHandle addTrace(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
        RenderGraphResourceHandle opaqueColor, RenderGraphResourceHandle depthHierarchy,
        RenderGraphResourceHandle normalRoughness, const CameraView& view, const ScreenSpaceReflectionOptions& options);
    RenderGraphResourceHandle addComposite(RenderGraph& graph, ShaderLibrary& shaders,
        RenderGraphResourceHandle opaqueColor, RenderGraphResourceHandle trace, const SceneReflectionTerms& surface);
    std::shared_ptr<const ScreenSpaceReflectionMeasurement> addMeasurement(RenderGraph& graph, RenderContext& context,
        ShaderLibrary& shaders, RenderGraphResourceHandle trace, RenderGraphResourceHandle depthHierarchy,
        RenderGraphResourceHandle normalRoughness, const CameraView& view, const ScreenSpaceReflectionOptions& options);

private:
    SceneTextureHierarchy colorPyramid_{SceneTextureHierarchy::Kind::LinearColor};
    std::unique_ptr<Geometry> quad_;
};

NAMESPACE_END
