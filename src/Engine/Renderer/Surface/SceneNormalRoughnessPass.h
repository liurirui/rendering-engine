#pragma once

#include <Base/Camera.h>
#include <Renderer/RenderGraph/RenderGraphResource.h>
#include <memory>

class RenderGraph;

NAMESPACE_START

class RenderQueue;
class ShaderLibrary;

RenderGraphExportHandle addSceneNormalRoughnessPass(RenderGraph& graph, ShaderLibrary& shaders, std::shared_ptr<const RenderQueue> queue,
    glm::ivec2 extent, const CameraView& rasterView, float materialMipBias);

NAMESPACE_END
