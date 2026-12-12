#pragma once

#include "MeshRange.h"
#include <optional>

NAMESPACE_START

struct MeshAsset;

enum class MeshBasisMode { Normals, Tangents, NormalsAndTangents };

struct MeshBasisEdit {
    MeshRange surface; // 当前子网格所选 LOD 的索引范围。
    std::optional<std::uint32_t> face; // 整个索引缓冲内的绝对面号，留空选整段。
    MeshBasisMode mode;
};

// 候选须已按当前顶点位置和索引建树，失败时丢弃候选。切线使用 UV0，单算切线要求已有法线。
// 仅修改选中有效面的顶点。首次启用的属性需要为整个缓冲初始化，其他属性保持原值。
bool rebuildMeshBasis(MeshAsset& candidate, const MeshBasisEdit& edit);

NAMESPACE_END
