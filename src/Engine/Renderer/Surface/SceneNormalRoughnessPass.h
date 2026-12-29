#pragma once
#include "Precipitation.h"
#include "SceneVelocityPass.h"

#include <Base/Camera.h>
#include <Renderer/RenderGraph/RenderGraphResource.h>
#include <memory>

class RenderGraph;

NAMESPACE_START

class RenderQueue;
class ShaderLibrary;

struct SceneNormalRoughnessOutput {
    RenderGraphResourceHandle normalRoughness;
    RenderGraphResourceHandle depth;
    SceneVelocityOutputs velocity;
};

// 两个附件均对齐当前光栅网格。仅在有屏幕空间消费者时保留设备深度供后续阶段采样。
SceneNormalRoughnessOutput addSceneNormalRoughnessPass(RenderGraph& graph, ShaderLibrary& shaders,
    std::shared_ptr<const RenderQueue> queue, glm::ivec2 extent, const CameraView& rasterView,
    float materialMipBias, bool retainDepth, const Precipitation& precipitation = {},
    const CameraView* stableView = nullptr, const CameraView* previousStableView = nullptr);

NAMESPACE_END
