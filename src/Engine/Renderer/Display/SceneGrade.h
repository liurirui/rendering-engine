#pragma once

#include <Renderer/RenderFrameOptions.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <memory>

NAMESPACE_START

class Geometry;
class Shader;
class ShaderLibrary;

struct SceneGradeInputs {
    RenderGraphResourceHandle atlas;
    RenderGraphResourceHandle volume;
    bool preservesGray = false;
};

class SceneGrade {
public:
    SceneGrade(RenderContext& context, ShaderLibrary& shaders);
    ~SceneGrade();

    SceneGradeInputs schedule(RenderGraph& graph, const SceneGradeOptions& options, const Geometry& quad);
    void finish(const RenderGraph& graph, const SceneGradeInputs& inputs);

private:
    bool prepareAtlas();
    bool prepareVolume();
    RenderGraphResourceHandle bakeAtlas(RenderGraph& graph, const SceneGradeOptions& settings,
        const std::shared_ptr<Shader>& shader, const Geometry& quad);
    RenderGraphResourceHandle copyVolume(RenderGraph& graph, RenderGraphResourceHandle atlas,
        const std::shared_ptr<const ComputePipeline>& pipeline);

    RenderContext& context_;
    ShaderLibrary& shaders_;
    std::unique_ptr<RenderTarget> atlas_;
    std::shared_ptr<Texture2D> volume_;
    std::shared_ptr<Shader> bakeProgram_;
    std::uint64_t bakeRevision_ = 0;
    std::shared_ptr<const ComputePipeline> copyProgram_;
    SceneGradeOptions settings_;
    bool atlasReady_ = false;
    bool volumeReady_ = false;
};

NAMESPACE_END
