#pragma once

#include <Renderer/FrameColorCandidates.h>
#include <functional>
#include <glm/vec2.hpp>

namespace realtimerenderingengine {

class Geometry;
class Shader;
class ShaderLibrary;
struct DisplayOptions;
enum class TemporalDebugView;

struct TemporalDebugInputs {
    RenderGraphResourceHandle scene, current, motion, reprojected, validated, clipped, feedback;
};

class DisplayRenderer {
public:
    DisplayRenderer(RenderContext& context, ShaderLibrary& shaders);
    ~DisplayRenderer();

    FrameColorCandidates render(RenderGraph& graph, const FrameColorCandidates& hdr,
        int width, int height, const DisplayOptions& options);
    RenderGraphResourceHandle addTemporalDebug(RenderGraph& graph, TemporalDebugView mode, const TemporalDebugInputs& inputs,
        glm::ivec2 extent, glm::vec2 jitterPixels, float exposure, bool hasPrevious);

private:
    RenderGraphResourceHandle addPass(RenderGraph& graph, const FrameColorCandidates& inputs,
        int width, int height, const char* name, const char* technique,
        const std::function<void(Shader&, const Texture2D&, const RenderGraphPassInputs&)>& setParameters,
        const FrameColorCandidates& extraSamples = {});

    RenderContext& context_;
    ShaderLibrary& shaders_;
    std::unique_ptr<Geometry> quad_;
};

} // 命名空间 realtimerenderingengine 结束
