#include "RenderQueue.h"

#include <Assets/Material.h>
#include <algorithm>
#include <cstdint>
#include <tuple>

NAMESPACE_START

namespace {

auto opaqueStateKey(const RenderItem& item) {
    // 同一基础 MaterialAsset 的不同实例覆盖不能被当成同一绑定状态排序。
    const auto material = reinterpret_cast<std::uintptr_t>(item.materialInstance ?
        static_cast<const void*>(item.materialInstance.get()) : static_cast<const void*>(item.materialAsset.get()));
    const auto mesh = reinterpret_cast<std::uintptr_t>(item.meshResource.get());
    return std::tuple<const std::string&, const decltype(item.shader.defines)&, std::uintptr_t, std::uintptr_t>(
        item.shader.name, item.shader.defines, material, mesh);
}

} // 匿名命名空间结束

void RenderQueue::clear() {
    shadowCasters.clear();
    opaqueItems.clear();
    transparentItems.clear();
    stats = RenderStats();
}

void RenderQueue::sort() {
    // 不透明物体优先减少 Shader/Material/Mesh 状态切换；透明物体必须从远到近混合。
    std::stable_sort(opaqueItems.begin(), opaqueItems.end(), [](const RenderItem& lhs, const RenderItem& rhs) {
        const auto left = opaqueStateKey(lhs);
        const auto right = opaqueStateKey(rhs);
        return left == right ? lhs.cameraDistance < rhs.cameraDistance : left < right;
    });
    // 相机移动不影响灯的深度内容。投影体队列顺序仅取决于绘制状态和输入顺序。
    std::stable_sort(shadowCasters.begin(), shadowCasters.end(), [](const RenderItem& lhs, const RenderItem& rhs) {
        return opaqueStateKey(lhs) < opaqueStateKey(rhs);
    });
    std::stable_sort(transparentItems.begin(), transparentItems.end(), [](const RenderItem& lhs, const RenderItem& rhs) {
        return lhs.cameraDistance > rhs.cameraDistance;
    });
}

NAMESPACE_END
