#pragma once

#include <Renderer/RenderFrameInput.h>

NAMESPACE_START

struct CameraView;

struct alignas(16) FroxelMediumData {
    glm::mat4 localFromWorld{1.f};
    glm::vec4 albedoExtinction{0.f};
    glm::vec4 shapeNoise{0.f}; // 形状、强度、频率、边缘宽度，负宽度标记旧介质。
    glm::vec4 phaseAmbient{0.f}; // 噪声格坐标偏移和基础入射强度。
};

struct FroxelLocalMedia {
    std::vector<FroxelMediumData> media;
    // 前 tileCount+1 个值为绝对偏移，后面连续保存各瓦片的候选介质编号。
    std::vector<std::uint32_t> tileTable;
};

// 超出 RHI 可绑定的存储范围时返回空值。有效但不与视锥相交的介质不会进入表。
std::optional<FroxelLocalMedia> buildFroxelLocalMedia(const std::vector<RenderFogMedium>& entries, const CameraView& view,
    glm::uvec2 sceneExtent, glm::uvec2 tileExtent, std::uint32_t tileSize, float maxDistance, float sceneSeconds, std::uint64_t maxStorageBytes);

NAMESPACE_END
