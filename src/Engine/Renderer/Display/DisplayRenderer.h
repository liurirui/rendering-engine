#pragma once

#include <Renderer/FrameColorCandidates.h>
#include <functional>

namespace realtimerenderingengine {

class Geometry;
class Shader;
class ShaderLibrary;
struct DisplayOptions;

class DisplayRenderer {
public:
    DisplayRenderer(RenderContext& context, ShaderLibrary& shaders);
    ~DisplayRenderer();

    FrameColorCandidates render(RenderGraph& graph, const FrameColorCandidates& hdr,
        int width, int height, const DisplayOptions& options);

private:
    RenderGraphResourceHandle addPass(RenderGraph& graph, const FrameColorCandidates& inputs,
        int width, int height, const char* name, const char* technique,
        const std::function<void(Shader&, const Texture2D&)>& setParameters);

    RenderContext& context_;
    ShaderLibrary& shaders_;
    std::unique_ptr<Geometry> quad_;
};

} // namespace realtimerenderingengine
