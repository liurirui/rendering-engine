#pragma once

#include <Base/Constants.h>
#include <RHI/RenderContext.h>
#include <Renderer/RenderGraph/RenderGraphResource.h>
#include <glm/mat4x4.hpp>

class RenderGraph;

NAMESPACE_START

class ShaderLibrary;

class SceneTextureHierarchy {
public:
    enum class Kind { ViewDepth, LinearColor };
    explicit SceneTextureHierarchy(Kind kind) : kind_(kind) {}
    static bool supported(RenderContext& context);
    RenderGraphResourceHandle addPasses(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
        RenderGraphResourceHandle source, const glm::mat4& projection);

private:
    bool prepare(RenderContext& context, std::uint32_t width, std::uint32_t height);
    Kind kind_;
    std::unique_ptr<Texture2D> texture_;
    FrameBufferInfo baseFramebuffer_;
    std::unique_ptr<Geometry> quad_;
};

NAMESPACE_END
