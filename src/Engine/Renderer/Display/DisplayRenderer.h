#pragma once

#include <Renderer/FrameColorCandidates.h>

namespace realtimerenderingengine {

class Geometry;
class ShaderLibrary;
struct DisplayOptions;

class DisplayRenderer {
public:
    DisplayRenderer(RenderContext& context, ShaderLibrary& shaders);
    ~DisplayRenderer();

    RenderGraphResourceHandle render(RenderGraph& graph, const FrameColorCandidates& hdr,
        int width, int height, const DisplayOptions& options);

private:
    RenderContext& context_;
    ShaderLibrary& shaders_;
    std::unique_ptr<Geometry> quad_;
};

} // namespace realtimerenderingengine
