#pragma once

#include "SceneNormalRoughnessPass.h"
#include <Renderer/RenderFrameOptions.h>

NAMESPACE_START

class Geometry;

struct ScreenSpaceAoOutput {
    RenderGraphResourceHandle half;
    RenderGraphResourceHandle full;
};

ScreenSpaceAoOutput addScreenSpaceAoPasses(RenderGraph& graph, ShaderLibrary& shaders, const Geometry& quad,
    SceneNormalRoughnessOutput surface, glm::ivec2 extent, const CameraView& view, const ScreenSpaceAoOptions& options);

NAMESPACE_END
