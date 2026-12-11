#pragma once

#include <Base/Camera.h>
#include <Renderer/RenderGraph/RenderGraphResource.h>

class RenderGraph;

NAMESPACE_START

class Geometry;
class ShaderLibrary;

// 透明阶段前复制不透明线性 HDR 和正向视深。RGB 为颜色，A 为世界单位视深，清屏为零视深。
RenderGraphResourceHandle addTransmissionInput(RenderGraph& graph, ShaderLibrary& shaders, const Geometry& quad,
    RenderGraphResourceHandle opaqueColor, RenderGraphResourceHandle opaqueDepth, const CameraView& view);

NAMESPACE_END
