#include "RenderQueue.h"

#include <Assets/Material.h>
#include <algorithm>
#include <tuple>
#include <unordered_map>

NAMESPACE_START

namespace {

const void* materialIdentity(const RenderItem& item) {
    // 同一基础材质的不同实例覆盖使用各自的绑定。
    if (item.materialInstance) return item.materialInstance.get();
    return item.materialAsset.get();
}

void sortByState(std::vector<RenderItem>& items, bool frontToBack) {
    if (items.size() < 2) return;

    // 地址只用来判断是否同一资源。按首次提交顺序编号，重开项目后等深片元仍以相同次序竞争。
    std::unordered_map<const void*, std::size_t> materials;
    std::unordered_map<const MeshResource*, std::size_t> meshes;
    for (const auto& item : items) {
        materials.try_emplace(materialIdentity(item), materials.size());
        meshes.try_emplace(item.meshResource.get(), meshes.size());
    }
    const auto key = [&](const RenderItem& item) {
        return std::tie(item.shader.name, item.shader.defines,
            materials.at(materialIdentity(item)), meshes.at(item.meshResource.get()));
    };
    std::stable_sort(items.begin(), items.end(), [&](const RenderItem& lhs, const RenderItem& rhs) {
        const auto left = key(lhs);
        const auto right = key(rhs);
        if (frontToBack && left == right) return lhs.cameraDistance < rhs.cameraDistance;
        return left < right;
    });
}

} // 匿名命名空间结束

void RenderQueue::clear() {
    shadowCasters.clear();
    opaqueItems.clear();
    transparentItems.clear();
    stats = RenderStats();
    enableInstancing = false;
    executionStats.reset();
}

void RenderQueue::sort() {
    sortByState(opaqueItems, true);
    // 移动相机不应改变投影体的提交顺序。
    sortByState(shadowCasters, false);
    std::stable_sort(transparentItems.begin(), transparentItems.end(), [](const RenderItem& lhs, const RenderItem& rhs) {
        return lhs.cameraDistance > rhs.cameraDistance;
    });
}

NAMESPACE_END
