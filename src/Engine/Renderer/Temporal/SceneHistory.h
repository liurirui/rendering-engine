#pragma once

#include <Renderer/RenderGraph/RenderGraph.h>
#include <Renderer/RenderTarget.h>
#include <array>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>

NAMESPACE_START
class ShaderLibrary;

// 每个视口独占一对目标。只有本次捕获和场景 HDR 均已成功发布，才交换读写位置。
struct SceneHistoryTargets {
    std::array<std::unique_ptr<RenderTarget>, 2> targets;
    unsigned writeIndex = 0;
    bool hasPrevious = false;
};

struct ReprojectionExports {
    RenderGraphExportHandle raw;
    RenderGraphExportHandle depthValidated;
    RenderGraphExportHandle colorClipped;
};

class SceneHistoryCapture {
public:
    RenderGraphResourceHandle addPass(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
        SceneHistoryTargets& history, RenderGraphResourceHandle color, RenderGraphResourceHandle depth,
        glm::ivec2 extent, glm::vec2 jitterPixels, const glm::mat4& projection);
    ReprojectionExports addReprojection(RenderGraph& graph, ShaderLibrary& shaders, const Texture2D& previous, RenderGraphResourceHandle current,
        RenderGraphResourceHandle velocity, RenderGraphResourceHandle validity, glm::vec2 jitterPixels, bool hasPreviousDepth, bool clipColors);
private:
    enum class Filter { DepthTest, ColorClip };
    RenderGraphResourceHandle addFilter(RenderGraph& graph, ShaderLibrary& shaders, Filter filter, RenderGraphResourceHandle history,
        RenderGraphResourceHandle reference, glm::ivec2 extent, glm::vec2 jitterPixels);
    std::unique_ptr<Geometry> quad_;
};

NAMESPACE_END
