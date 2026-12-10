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

class SceneHistoryCapture {
public:
    RenderGraphResourceHandle addPass(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
        SceneHistoryTargets& history, RenderGraphResourceHandle color, RenderGraphResourceHandle depth,
        glm::ivec2 extent, glm::vec2 jitterPixels, const glm::mat4& projection);
    RenderGraphExportHandle addReprojection(RenderGraph& graph, ShaderLibrary& shaders, const Texture2D& previous, RenderGraphResourceHandle current,
        RenderGraphResourceHandle velocity, RenderGraphResourceHandle validity, glm::vec2 jitterPixels);
private:
    std::unique_ptr<Geometry> quad_;
};

NAMESPACE_END
