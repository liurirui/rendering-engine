#pragma once

#include <Renderer/FrameColorCandidates.h>
#include <glm/vec2.hpp>

NAMESPACE_START

class Geometry;
class ShaderLibrary;
struct CameraView;
struct DepthOfFieldOptions;

struct DepthOfFieldOutput {
    RenderGraphResourceHandle color;
    RenderGraphResourceHandle circleOfConfusion;
};

DepthOfFieldOutput scheduleDepthOfField(RenderGraph& graph, ShaderLibrary& shaders, const Geometry& quad,
    const FrameColorCandidates& hdr, RenderGraphResourceHandle sceneDepth, const FrameColorCoordinates& coordinates,
    glm::ivec2 lensExtent, glm::ivec2 displayExtent, glm::vec2 jitterUV, const CameraView& camera, const DepthOfFieldOptions& options);

NAMESPACE_END
