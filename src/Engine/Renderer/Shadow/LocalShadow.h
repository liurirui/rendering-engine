#pragma once

#include <Renderer/RenderFrameOptions.h>
#include <glm/glm.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

NAMESPACE_START

class PointLight;
class SpotLight;
class MeshResource;
class Texture2D;
class RenderQueue;
struct FrameSubmission;

inline constexpr std::size_t maxForwardPointLights = 8;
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

struct ForwardPointLight {
    const PointLight* light = nullptr;
    // 按 +X、-X、+Y、-Y、+Z、-Z 连续分配，负值表示只有光照。
    int firstShadowTile = -1;
};

struct LocalShadowPlan {
    std::vector<ForwardPointLight> points;
    std::vector<ForwardSpotLight> spots;
    std::vector<ShadowAtlasTile> tiles;
    int tileResolution = 0;
    int tilesPerRow = 0;
    LocalShadowStats stats;
};

LocalShadowPlan planLocalShadows(const std::vector<const SpotLight*>& spots,
    const std::vector<const PointLight*>& points, const LocalShadowOptions& options, std::uint32_t maxTextureDimension);

struct LocalShadowCasterContent {
    std::weak_ptr<const MeshResource> mesh;
    std::weak_ptr<const Texture2D> mask;
    glm::mat4 worldMatrix{1.f};
    bool doubleSided = false;
    bool masked = false;
    float opacity = 1.f;
    float alphaCutoff = 0.f;

    bool operator==(const LocalShadowCasterContent& other) const;
};

struct LocalShadowTileContent {
    ShadowAtlasTile view;
    std::vector<LocalShadowCasterContent> casters;
    // 可被其他阶段写入的遮罩纹理没有内容世代，每帧重新绘制其影响的瓦片。
    bool reusable = true;
};

LocalShadowTileContent describeLocalShadowTile(const ShadowAtlasTile& view, const RenderQueue& queue);

// 缓存只持有投影和深度绘制输入的快照。原生纹理仍由 MeshRenderer 持有。
class LocalShadowCache {
public:
    bool canPreserve(int tileResolution, int columns, std::uint64_t programRevision) const;
    bool matches(const LocalShadowTileContent& candidate) const;
    void publish(std::vector<LocalShadowTileContent> refreshed, int tileResolution, int columns,
        std::uint64_t programRevision, std::shared_ptr<const FrameSubmission> submission);
    void clear();

private:
    std::array<std::optional<LocalShadowTileContent>, maxLocalShadowTiles> tiles_;
    int tileResolution_ = 0;
    int columns_ = 0;
    std::uint64_t programRevision_ = 0;
    std::shared_ptr<const FrameSubmission> submission_;
};

NAMESPACE_END
