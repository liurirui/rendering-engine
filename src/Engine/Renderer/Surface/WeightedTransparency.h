#pragma once

#include <Base/Constants.h>
#include <Renderer/RenderGraph/RenderGraphPass.h>
#include <RHI/RenderContext.h>
#include <functional>

class RenderGraph;

NAMESPACE_START

class ShaderLibrary;

using DrawWeightedTransparency = std::function<RenderGraphPassResult(RenderContext*, const RenderGraphPassInputs&, FrameBufferInfo&)>;

// 累加借用主场景深度作只读测试。两个颜色槽分别保存加权 HDR 与加权泛光。
void addWeightedTransparency(RenderGraph& graph, ShaderLibrary& shaders, const Geometry& quad,
    RenderGraphResourceHandle sceneColor, RenderGraphResourceHandle bloomMask, RenderGraphResourceHandle sceneDepth,
    FrameBufferInfo& sceneLoadTarget, std::vector<RenderGraphResourceAccess> lighting,
    DrawWeightedTransparency draw, std::function<void()> applied);

NAMESPACE_END
