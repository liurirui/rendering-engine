#include "FroxelDirectionalLighting.h"

#include <Base/Light.h>
#include <Renderer/RenderFrameOptions.h>
#include <algorithm>
#include <cmath>

NAMESPACE_START

// 与 froxel_fog_storage.glsl 的固定位宽和列主序一致。
static_assert(sizeof(FroxelDirectionalParameters) == 368 && offsetof(FroxelDirectionalParameters, cascadeEnds) == 256 &&
    offsetof(FroxelDirectionalParameters, cascadeBlendStarts) == 272 && offsetof(FroxelDirectionalParameters, constantDepthBias) == 288 &&
    offsetof(FroxelDirectionalParameters, propagationAndAnisotropy) == 304 && offsetof(FroxelDirectionalParameters, colorIntensity) == 320 &&
    offsetof(FroxelDirectionalParameters, globalAlbedo) == 336 && offsetof(FroxelDirectionalParameters, shadow) == 352);

std::optional<FroxelDirectionalLighting> prepareFroxelDirectionalLighting(const FroxelDirectionalInput& input,
    const FroxelDirectionalLightingOptions& options) {
    if (!options.enabled || !input.light || !input.light->isActive() || !std::isfinite(options.anisotropy) ||
        glm::any(glm::isnan(options.scatteringAlbedo)) || glm::any(glm::isinf(options.scatteringAlbedo))) return {};

    FroxelDirectionalLighting result{};
    auto& parameters = result.parameters;
    parameters.clipFromWorld.fill(glm::mat4(1.f));
    parameters.propagationAndAnisotropy = {glm::normalize(input.light->getDirection()), std::clamp(options.anisotropy, -.95f, .95f)};
    parameters.colorIntensity = {input.light->getColor(), input.light->getIntensity()};
    parameters.globalAlbedo = {glm::clamp(options.scatteringAlbedo, 0.f, 1.f), 0.f};

    const auto& settings = input.light->shadowSettings;
    const auto filtering = directionalShadowFiltering(settings);
    parameters.shadow.y = static_cast<std::uint32_t>(filtering.radius);
    if (input.depth.isValid()) {
        result.singleDepth = input.depth;
        parameters.shadow.x = 1;
        parameters.clipFromWorld[0] = input.clipFromWorld;
        parameters.constantDepthBias.x = filtering.constantBiasTexels *
            directionalShadowDepthPerTexel(input.clipFromWorld, settings.width, settings.height);
    }
    if (input.atlas.isValid() && input.cascades && input.cascades->count > 1) {
        // 级联实际可采样时使用这份快照。单区快照继续与前向渲染的低档路径对应。
        result.cascadeAtlas = input.atlas;
        auto& cascadeParameters = result.cascadeParameters.emplace(parameters);
        cascadeParameters.shadow.x = static_cast<std::uint32_t>(input.cascades->count);
        for (std::size_t i = 0; i < input.cascades->count; ++i) {
            const auto& cascade = input.cascades->views[i];
            const auto component = static_cast<glm::vec4::length_type>(i);
            cascadeParameters.clipFromWorld[i] = cascade.clipFromWorld;
            cascadeParameters.cascadeEnds[component] = cascade.endDistance;
            cascadeParameters.cascadeBlendStarts[component] = cascade.blendStartDistance;
            cascadeParameters.constantDepthBias[component] = filtering.constantBiasTexels *
                directionalShadowDepthPerTexel(cascade.clipFromWorld, settings.width, settings.height);
        }
    }
    return result;
}

NAMESPACE_END
