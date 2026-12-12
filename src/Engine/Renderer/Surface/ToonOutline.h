#pragma once

#include <Base/Camera.h>
#include <Renderer/RenderGraph/RenderGraphResource.h>

class RenderGraph;

NAMESPACE_START

struct FrameBufferInfo;
class Geometry;
class RenderContext;
struct RenderTargetDesc;
class ShaderLibrary;

// 两个浮点附件与实际场景颜色一起写入。设备需要支持四个独立颜色输出。
RenderGraphFramebufferViews createToonOutlineCapture(RenderGraph& graph, RenderContext& context, glm::ivec2 extent);
void addToonOutline(RenderGraph& graph, ShaderLibrary& shaders, const Geometry& quad,
    const RenderGraphFramebufferViews& surface, const CameraView& view, glm::vec2 displayPixelsPerScenePixel,
    float maxWidth, RenderGraphResourceHandle sceneColor, RenderGraphResourceHandle sceneDepth, FrameBufferInfo& composite);

NAMESPACE_END
