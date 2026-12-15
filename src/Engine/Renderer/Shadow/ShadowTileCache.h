#pragma once

#include <Assets/Material.h>
#include <Assets/MeshRange.h>
#include <glm/glm.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

NAMESPACE_START

class MeshResource;
class Texture2D;
class RenderQueue;
struct RenderItem;
class Shader;
struct FrameSubmission;
struct MeshDeformationFrame;

inline constexpr std::uint32_t maxShadowCacheTiles = 16;

struct ShadowAtlasTile {
    std::uint32_t index = 0;
    glm::mat4 clipFromWorld{1.f};
    // 透视深度的倒数项系数 B，归一化深度等于 A - B / 正向视距。
    float perspectiveDepthScale = 0.f;
};

struct ShadowCasterContent {
    std::weak_ptr<const MeshResource> mesh;
    std::weak_ptr<const Texture2D> mask;
    glm::mat4 worldMatrix{1.f};
    bool doubleSided = false;
    bool masked = false;
    float opacity = 1.f;
    float alphaCutoff = 0.f;
    MaterialUV maskUV;
    MeshRange range;
    std::uint64_t geometryRevision = 0;
    std::shared_ptr<const MeshDeformationFrame> deformation;
    std::weak_ptr<const Shader> deformationShader;
    std::uint64_t deformationShaderRevision = 0;

    bool matches(const RenderItem& item) const;
};

struct ShadowTileContent {
    ShadowAtlasTile view;
    std::vector<ShadowCasterContent> casters;
    // 可被其他阶段写入的遮罩纹理没有内容世代，每帧重新绘制其影响的瓦片。
    bool reusable = true;
};

ShadowTileContent describeShadowTile(const ShadowAtlasTile& view, const RenderQueue& queue);

// 缓存只持有投影和深度绘制输入的快照。原生纹理仍由 MeshRenderer 持有。
class ShadowTileCache {
public:
    bool canPreserve(glm::ivec2 tileExtent, int columns, std::uint64_t programRevision) const;
    bool matches(const ShadowAtlasTile& view, const RenderQueue& queue) const;
    void publish(std::vector<ShadowTileContent> refreshed, glm::ivec2 tileExtent, int columns,
        std::uint64_t programRevision, std::shared_ptr<const FrameSubmission> submission);
    void clear();

private:
    std::array<std::optional<ShadowTileContent>, maxShadowCacheTiles> tiles_;
    glm::ivec2 tileExtent_{0};
    int columns_ = 0;
    std::uint64_t programRevision_ = 0;
    std::shared_ptr<const FrameSubmission> submission_;
};

NAMESPACE_END
