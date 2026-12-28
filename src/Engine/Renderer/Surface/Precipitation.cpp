#include "Precipitation.h"
#include <RHI/RenderContext.h>
#include <RHI/Shader.h>
#include <glm/trigonometric.hpp>

NAMESPACE_START

void Precipitation::declareRead(std::vector<RenderGraphResourceAccess>& accesses) const {
    if (!depth.isValid()) return;
    using Access = RenderGraphResourceAccess;
    accesses.push_back(cached ? Access::sampleIfAvailable(depth) : Access::sampleIfWritten(depth));
}

void Precipitation::bind(RenderContext& context, Shader& shader, const RenderGraphPassInputs& inputs, bool particles) const {
    if (context.backend() != RenderBackend::OpenGL) return;
    const auto* texture = depth.isValid() ? inputs.sampledTexture(depth) : nullptr;
    // 不透明阶段的 17 号槽与透明雾分时使用。粒子阶段的 0、1 已分配给场景深度和图集。
    const int slot = particles ? 2 : 17;
    const bool ready = texture && context.bindPassTexture2D(slot, *texture);
    shader.setBool("hasPrecipitationDepth", ready);
    if (!ready) return;
    shader.setInt("precipitationDepth", slot);
    shader.setMat4("precipitationClip", clipFromWorld);
    if (particles) return;
    shader.setVec3("groundWeather", surface.wetness, surface.puddles, surface.snow);
    shader.setVec3("surfaceClimate", time, surface.rippleStrength, std::cos(glm::radians(surface.snowSlopeDegrees)));
    shader.setFloat("shoreHeight", surface.waterHeight.value_or(-1.e20f));
}

NAMESPACE_END
