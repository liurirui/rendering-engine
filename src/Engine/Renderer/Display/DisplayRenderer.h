#pragma once

#include <Renderer/FrameColorCandidates.h>
#include "DisplayEffect.h"
#include "SceneGrade.h"
#include <chrono>
#include <functional>
#include <glm/vec2.hpp>

namespace realtimerenderingengine {

class AssetManager;
class Geometry;
class Shader;
class ShaderLibrary;
struct ShaderHandle;
enum class SmaaView;
struct DisplayOptions;
enum class TemporalDebugView;

struct TemporalDebugInputs {
    RenderGraphResourceHandle scene, current, motion, reprojected, validated, clipped, feedback;
};

class DisplayRenderer {
public:
    DisplayRenderer(RenderContext& context, AssetManager& assets);
    ~DisplayRenderer();
    bool registerEffect(DisplayEffect effect);
    bool enableEffect(std::string_view id, bool enabled);
    bool unregisterEffect(std::string_view id);
    void addRegisteredEffects(RenderGraph& graph, FrameColorCandidates& color, glm::ivec2 extent,
        DisplayEffectStage stage, RenderGraphResourceHandle sceneDepth, RenderGraphResourceHandle exposureState);

    FrameColorCandidates render(RenderGraph& graph, const FrameColorCandidates& hdr,
        int width, int height, const DisplayOptions& options);
    FrameColorCandidates render(RenderGraph& graph, const FrameColorCandidates& hdr,
        int width, int height, const DisplayOptions& options, RenderGraphResourceHandle exposureState, float timeSeconds = 0.f);
    bool sampledExposureState() const { return sampledExposureState_; }
    SceneGradeStatus appliedSceneGrade() const { return appliedSceneGrade_; }
    bool appliedLens(const RenderGraph& graph) const { return lensOutput_.isValid() && graph.wasWritten(lensOutput_); }
    bool lensRemapsCoordinates() const { return lensRemapsCoordinates_; }
    void finish(const RenderGraph& graph) { sceneGrade_.finish(graph, gradeInputs_); }
    RenderGraphResourceHandle addTemporalDebug(RenderGraph& graph, TemporalDebugView mode, const TemporalDebugInputs& inputs,
        glm::ivec2 displayExtent, glm::vec2 jitterUV, float exposure, bool hasPrevious);

private:
    RenderGraphResourceHandle addSmaa(RenderGraph& graph, RenderGraphResourceHandle color,
        int width, int height, SmaaView view);
    bool loadSmaaLookups();
    RenderGraphResourceHandle addPass(RenderGraph& graph, const FrameColorCandidates& inputs,
        int width, int height, std::string name, const ShaderHandle& technique,
        const std::function<void(Shader&, const Texture2D&, const RenderGraphPassInputs&)>& setParameters,
        std::vector<RenderGraphResourceAccess> extraSamples = {}, TextureFormat colorFormat = TextureFormat::RGBA16_Float,
        RenderGraphResourceHandle exposureState = {}, const SceneGradeInputs& grade = {},
        const std::vector<RenderGraphResourceHandle>& requiredSamples = {}, const DisplayEffect* registered = nullptr);

    RenderContext& context_;
    AssetManager& assets_;
    std::shared_ptr<Texture2D> smaaArea_;
    std::shared_ptr<Texture2D> smaaSearch_;
    std::chrono::steady_clock::time_point retrySmaaLookupsAt_{};
    ShaderLibrary& shaders_;
    std::vector<DisplayEffect> registeredEffects_;
    SceneGrade sceneGrade_;
    SceneGradeInputs gradeInputs_;
    RenderGraphResourceHandle lensOutput_;
    SceneGradeStatus appliedSceneGrade_ = SceneGradeStatus::Off;
    std::unique_ptr<Geometry> quad_;
    bool sampledExposureState_ = false;
    bool lensRemapsCoordinates_ = false;
};

} // 命名空间 realtimerenderingengine 结束
