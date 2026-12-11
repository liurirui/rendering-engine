#pragma once

#include <Renderer/RenderFrameOptions.h>
#include <Renderer/RenderGraph/RenderGraphResource.h>

class RenderGraph;

NAMESPACE_START

class Geometry;
class ShaderLibrary;
struct CameraView;
struct FrameBufferInfo;
struct FroxelFogGrid;

struct AnalyticFog {
    glm::vec3 color;
    float logEyeExtinction; // 相机高度处，以 m⁻¹ 表示的消光取自然对数。
    float heightFalloff;
    float maxDistance;
};

std::optional<AnalyticFog> resolveAnalyticFog(const AnalyticFogOptions& options, float eyeHeight,
    bool multisampled, bool shadowDebug, SceneFogStatus& status);

// 颜色和自发光附件均由场景渲染器持有。此阶段只采样不透明深度，并载入后混合两个附件。
void addSceneFogPass(RenderGraph& graph, ShaderLibrary& shaders, const Geometry& quad, FrameBufferInfo& target,
    RenderGraphResourceHandle color, RenderGraphResourceHandle emissive, RenderGraphResourceHandle depth,
    const CameraView& view, const std::optional<AnalyticFog>& fog, const FroxelFogGrid& grid, SceneFogStatus& status, FroxelFogStats& stats);

NAMESPACE_END
