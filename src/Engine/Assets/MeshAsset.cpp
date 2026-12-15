#include "AssetTypes.h"

#include <set>
#include <cmath>
#include <string_view>
#include <utility>

NAMESPACE_START

const MeshPrimitive* MeshAsset::primitive(const std::string& id) const {
    for (const auto& part : primitives)
        if (part.id == id) return &part;
    return nullptr;
}

bool MeshAsset::rebuildGeometry() {
    std::set<std::string_view> ids;
    for (const auto& part : primitives) {
        if (part.id.empty() || !ids.insert(part.id).second || part.levels.empty()) return false;
        const auto slot = materials.find(part.materialSlot);
        if (part.materialSlot.empty() || slot == materials.end() || !slot->second) return false;
        const bool automatic = part.levels.size() > 1 && part.levels[1].geometricError > 0.f;
        const MeshLevel* previous = nullptr;
        for (const auto& level : part.levels) {
            if (!level.range.valid(indices.size()) || !std::isfinite(level.geometricError)) return false;
            if (automatic && !level.range.indexCount) return false;
            if (!automatic || !previous) {
                if (level.geometricError != 0.f) return false;
            } else if (level.geometricError <= previous->geometricError ||
                level.range.indexCount >= previous->range.indexCount) return false;
            previous = &level;
        }
    }

    // 建树同时检查坐标、索引格式和顶点引用，成功后才能按索引访问顶点。
    auto candidate = std::make_shared<MeshBVH>();
    if (!candidate->build(*this)) return false;

    // 复用建树时的退化判定。默认整网格不需要额外的按面标记。
    std::vector<bool> degenerate;
    if (!primitives.empty()) {
        degenerate.resize(indices.size() / 3, true);
        for (const auto face : candidate->activeFaces()) degenerate[face] = false;
    }

    // 所有范围已校验，下面只更新派生值，不再分配内存。
    for (auto& part : primitives) {
        for (auto& level : part.levels) {
            level.bounds = {};
            level.degenerateFaces = 0;
            const std::size_t first = level.range.firstIndex;
            const auto end = first + level.range.indexCount;
            for (auto i = first; i < end; i += 3) {
                if (degenerate[i / 3]) {
                    ++level.degenerateFaces;
                    continue;
                }
                for (std::size_t j = 0; j < 3; ++j)
                    level.bounds.encapsulate(vertices[indices[i + j]].position);
            }
        }
    }
    degenerateFaces = indices.size() / 3 - candidate->activeFaces().size();
    localBounds = candidate->bounds();
    bvh = std::move(candidate);
    return true;
}

NAMESPACE_END
