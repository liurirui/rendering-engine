#pragma once

#include "SceneTextureHierarchy.h"
#include <Base/Camera.h>
#include <Renderer/RenderFrameOptions.h>

NAMESPACE_START

class ScreenSpaceReflection {
public:
    RenderGraphResourceHandle addTrace(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
        RenderGraphResourceHandle opaqueColor, RenderGraphResourceHandle depthHierarchy,
        RenderGraphResourceHandle normalRoughness, const CameraView& view, const ScreenSpaceReflectionOptions& options);

private:
    SceneTextureHierarchy colorPyramid_{SceneTextureHierarchy::Kind::LinearColor};
    std::unique_ptr<Geometry> quad_;
};

NAMESPACE_END
