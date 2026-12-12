#include "TransparentFog.h"

#include <Base/Camera.h>
#include <Renderer/RenderGraph/RenderGraphPass.h>
#include <RHI/Shader.h>

NAMESPACE_START

namespace {
// 前向材质、IBL 和阴影共用 0–16。透明雾为广域采样留两处独立纹理槽。
constexpr std::uint32_t integrationSlot = 17;
constexpr std::uint32_t mediumSlot = 18;
}

void declareTransparentFogInputs(std::vector<RenderGraphResourceAccess>& accesses, const TransparentFogInputs& fog) {
    if (!fog.froxel.composite) return;
    accesses.push_back(RenderGraphResourceAccess::sampleIfWritten(fog.froxel.integrated));
    accesses.push_back(RenderGraphResourceAccess::sampleIfWritten(fog.froxel.medium));
}

TransparentFogBindings prepareTransparentFog(const RenderGraphPassInputs& inputs,
    const TransparentFogInputs& fog, const CameraView& view, SceneFogStatus sceneFog, const FroxelFogStats& stats) {
    TransparentFogBindings bindings;
    if (sceneFog == SceneFogStatus::Analytic && fog.analytic) {
        bindings.analytic = &*fog.analytic;
        bindings.maxDistance = bindings.analytic->maxDistance;
    }
    if (sceneFog == SceneFogStatus::Froxel && fog.froxel.composite) {
        bindings.integrated = inputs.sampledTexture(fog.froxel.integrated);
        bindings.medium = inputs.sampledTexture(fog.froxel.medium);
        if (!bindings.integrated || !bindings.medium) return bindings;
        bindings.froxelComposite = fog.froxel.composite.get();
        bindings.tileSize = fog.froxel.tileSize;
        bindings.maxDistance = fog.froxel.maxDistance;
        bindings.interpolateIntegrated = stats.temporal == FroxelTemporalStatus::Seeded || stats.temporal == FroxelTemporalStatus::Reprojected;
    }
    if (bindings.active()) {
        bindings.raster = fog.raster;
        bindings.inverseProjection = glm::inverse(view.projection);
    }
    return bindings;
}

ScopedTransparentFogTextures::ScopedTransparentFogTextures(RenderContext& context, const TransparentFogBindings* fog)
    : context_(context) {
    if (!fog) return;
    if (fog->analytic) {
        ready_ = true;
        return;
    }
    if (!fog->integrated || !fog->medium || !context_.bindPassTexture3D(integrationSlot, *fog->integrated)) return;
    if (!context_.bindPassTexture3D(mediumSlot, *fog->medium)) {
        context_.restorePassTexture3D(integrationSlot);
        return;
    }
    borrowed_ = ready_ = true;
}

ScopedTransparentFogTextures::~ScopedTransparentFogTextures() {
    if (!borrowed_) return;
    context_.restorePassTexture3D(mediumSlot);
    context_.restorePassTexture3D(integrationSlot);
}

void TransparentFogBindings::setParameters(Shader& shader) const {
    shader.setFloat("fragmentFogMaxDistance", maxDistance);
    shader.setVec2("fragmentFogExtent", static_cast<float>(raster.x), static_cast<float>(raster.y));
    shader.setMat4("fragmentFogInverseProjection", inverseProjection);
    if (analytic) {
        shader.setVec3("fragmentFogColor", analytic->color);
        shader.setFloat("fragmentFogLogEyeExtinction", analytic->logEyeExtinction);
        shader.setFloat("fragmentFogHeightFalloff", analytic->heightFalloff);
    }
    if (froxelComposite) {
        shader.setInt("fragmentIntegratedFog", integrationSlot);
        shader.setInt("fragmentFogMedium", mediumSlot);
        shader.setInt("fragmentFogTileSize", static_cast<int>(tileSize));
        shader.setFloat("fragmentFogNearDistance", Camera::nearPlane);
        shader.setInt("fragmentFogInterpolateIntegrated", interpolateIntegrated ? 1 : 0);
    }
}

NAMESPACE_END
