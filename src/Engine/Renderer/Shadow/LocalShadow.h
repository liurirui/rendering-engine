#pragma once

#include <Renderer/RenderFrameOptions.h>
#include <glm/glm.hpp>
#include <cstddef>
#include <cstdint>
#include <vector>

NAMESPACE_START

class SpotLight;

inline constexpr std::size_t maxForwardSpotLights = 8;
inline constexpr std::uint32_t maxLocalShadowTiles = 16;

struct ShadowAtlasTile {
    std::uint32_t index = 0;
    glm::mat4 clipFromWorld{1.f};
    // 透视深度的倒数项系数 B，归一化深度等于 A - B / 正向视距。
    float perspectiveDepthScale = 0.f;
};

struct ForwardSpotLight {
    const SpotLight* light = nullptr;
    // 负值表示只有光照，正值或零对应已分配的图集瓦片。
    int shadowTile = -1;
};

struct LocalShadowPlan {
    std::vector<ForwardSpotLight> spots;
    std::vector<ShadowAtlasTile> tiles;
    int tileResolution = 0;
    int tilesPerRow = 0;
    LocalShadowStats stats;
};

LocalShadowPlan planSpotShadows(const std::vector<const SpotLight*>& lights, const LocalShadowOptions& options,
    std::uint32_t maxTextureDimension);

NAMESPACE_END
