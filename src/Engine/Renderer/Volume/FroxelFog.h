#pragma once

#include "AnalyticFog.h"
#include "FroxelDirectionalLighting.h"
#include <Renderer/RenderFrameInput.h>
#include <RHI/RenderContext.h>

NAMESPACE_START

struct ClusterLightGrid;
struct LocalShadowPlan;
class FroxelTemporalHistory;

struct FroxelLocalShadowInput {
    RenderGraphResourceHandle atlas;
    const LocalShadowPlan* plan = nullptr; // 建图时借用前向阴影的瓦片布局。
    bool needsThisFrameWrite = false;
};

struct FroxelFogGrid {
    RenderGraphResourceHandle integrated;
    RenderGraphResourceHandle medium;
    std::shared_ptr<Shader> composite;
    glm::uvec3 extent{0};
    std::uint32_t tileSize = 0;
    std::uint64_t imageBytes = 0;
    float maxDistance = 0.f;
    std::uint32_t localMediaCount = 0;
    std::uint32_t localTileReferences = 0;
};

RenderGraphResourceHandle addFroxelDebugSlice(RenderGraph& graph, ShaderLibrary& shaders, const Geometry& quad,
    const FroxelFogGrid& grid, FroxelDebugView mode, std::uint32_t slice, FroxelFogStats& stats);

class FroxelFog {
public:
    void trimImagesToBudget(std::uint64_t budgetBytes);
    FroxelFogGrid schedule(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders, const CameraView& view,
        glm::ivec2 sceneExtent, const AnalyticFog* fog, float maxDistance, float sceneSeconds, const std::vector<RenderFogMedium>& localMedia,
        const FroxelFogOptions& options, const FroxelDirectionalInput& directionalInput,
        const std::shared_ptr<const ClusterLightGrid>& clusterGrid, const FroxelLocalShadowInput& localShadowInput,
        FroxelTemporalHistory* history, FroxelFogStats& stats);

private:
    bool prepareImages(RenderContext& context, glm::uvec3 extent, std::uint64_t imageBytes);

    glm::uvec3 extent_{0};
    std::uint64_t imageBytes_ = 0;
    std::unique_ptr<Texture2D> medium_;
    std::unique_ptr<Texture2D> integrated_;
    std::unique_ptr<Buffer> parameters_;
    std::unique_ptr<Buffer> localMedia_;
    std::unique_ptr<Buffer> localTileTable_;
    std::unique_ptr<Buffer> directionalParameters_;
    std::unique_ptr<Buffer> directionalCascadeParameters_;
    std::unique_ptr<Buffer> localLightingParameters_;
};

NAMESPACE_END
