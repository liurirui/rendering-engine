#pragma once

#include "ShadowTileCache.h"
#include <Renderer/RenderFrameOptions.h>

NAMESPACE_START

struct LocalLights;

inline constexpr std::uint32_t maxLocalShadowTiles = maxShadowCacheTiles;

struct LocalShadowPlan {
    std::vector<ShadowAtlasTile> tiles;
    int tileResolution = 0;
    int tilesPerRow = 0;
    LocalShadowStats stats;
};

LocalShadowPlan planLocalShadows(LocalLights& lights, const LocalShadowOptions& options, std::uint32_t maxTextureDimension,
    bool includeClusteredLights = false);

NAMESPACE_END
