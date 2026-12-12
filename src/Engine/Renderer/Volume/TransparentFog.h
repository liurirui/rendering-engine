#pragma once

#include "FroxelFog.h"
#include <Renderer/RenderGraph/RenderGraphPass.h>

NAMESPACE_START

struct TransparentFogInputs {
    std::optional<AnalyticFog> analytic;
    FroxelFogGrid froxel;
    glm::ivec2 raster{0};
};

struct TransparentFogBindings {
    const AnalyticFog* analytic = nullptr;
    const Shader* froxelComposite = nullptr;
    const Texture2D* integrated = nullptr;
    const Texture2D* medium = nullptr;
    glm::ivec2 raster{0};
    glm::mat4 inverseProjection{1.f};
    float maxDistance = 0.f;
    std::uint32_t tileSize = 0;
    bool interpolateIntegrated = false;

    bool active() const { return analytic || froxelComposite; }
    void setParameters(Shader& shader) const;
};

// 一次绘制独占借用两处 3D 采样槽。任一绑定失败时，立即归还已经借到的槽。
class ScopedTransparentFogTextures {
public:
    ScopedTransparentFogTextures(RenderContext& context, const TransparentFogBindings* fog);
    ~ScopedTransparentFogTextures();
    ScopedTransparentFogTextures(const ScopedTransparentFogTextures&) = delete;
    ScopedTransparentFogTextures& operator=(const ScopedTransparentFogTextures&) = delete;
    bool ready() const { return ready_; }

private:
    RenderContext& context_;
    bool borrowed_ = false;
    bool ready_ = false;
};

void declareTransparentFogInputs(std::vector<RenderGraphResourceAccess>& accesses, const TransparentFogInputs& fog);
TransparentFogBindings prepareTransparentFog(const RenderGraphPassInputs& inputs,
    const TransparentFogInputs& fog, const CameraView& view, SceneFogStatus sceneFog, const FroxelFogStats& stats);

NAMESPACE_END
