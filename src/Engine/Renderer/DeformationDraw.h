#pragma once

#include <Assets/MeshRange.h>
#include <Base/Bounds.h>
#include <RHI/Geometry.h>
#include <cstdint>
#include <glm/glm.hpp>
#include <memory>
#include <optional>

NAMESPACE_START

class RenderContext;
class Shader;
struct MeshAsset;
struct MeshDeformationFrame;
struct RenderItem;
struct ShaderHandle;

struct SkinBatch {
    // 使用完整来源索引缓冲的面号，保持材质段、LOD 和拾取的对应关系。
    std::vector<std::uint32_t> sourceFaces;
    std::vector<std::uint16_t> sourceJoints;
};

struct DeformationBatch {
    std::shared_ptr<const Geometry> geometry;
    std::vector<glm::mat4> joints;
    std::vector<glm::mat4> previousJoints;
    std::vector<std::uint32_t> sourceFaces;
    MeshRange range;
};

struct DeformationDraw {
    std::vector<DeformationBatch> batches;
    std::size_t jointCapacity = 0;
    bool morph = false;
    bool hasPreviousPose = false;
};

std::optional<std::vector<SkinBatch>> splitSkinTriangles(const MeshAsset& asset, MeshRange range, std::size_t capacity);
std::shared_ptr<const DeformationDraw> prepareDeformationDraw(RenderContext& context,
    const MeshDeformationFrame& frame, MeshRange range, const MeshDeformationFrame* previous = nullptr);
Bounds deformationBounds(const MeshDeformationFrame& frame, Bounds localBounds);
void useDeformationDefines(ShaderHandle& handle, const DeformationDraw& draw);
void drawRenderItem(RenderContext& context, const Shader& shader, const RenderItem& item, bool velocity = false);

NAMESPACE_END
