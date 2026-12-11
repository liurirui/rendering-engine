#pragma once

#include <Base/Camera.h>
#include <Renderer/RenderGraph/RenderGraphResource.h>
#include <memory>
#include <optional>

class RenderGraph;

NAMESPACE_START

class RenderQueue;
class ShaderLibrary;

struct SceneVelocityOutputs {
    RenderGraphResourceHandle velocity;
    RenderGraphResourceHandle validity;
    bool hasPreviousDepth = false;
};

SceneVelocityOutputs addSceneVelocityPass(RenderGraph& graph, ShaderLibrary& shaders, std::shared_ptr<const RenderQueue> queue,
    glm::ivec2 extent, const CameraView& rasterView, const CameraView& stableView, const std::optional<CameraView>& previousView,
    bool requestPreviousDepth, float materialMipBias);

NAMESPACE_END
