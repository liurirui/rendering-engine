#include "RenderQueue.h"

#include <Assets/Material.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_map>

NAMESPACE_START

namespace {

const void* materialIdentity(const RenderItem& item) {
    // 同一基础材质的不同实例覆盖使用各自的绑定。
    if (item.materialInstance) return item.materialInstance.get();
    return item.materialAsset.get();
}

// 排序期间只搬动数字键。最后用提交序号打破平局，保留等深绘制和相同透明层的先后关系。
struct SortKey {
    std::size_t shader = 0, material = 0, mesh = 0;
    float distance = 0.f;
    std::size_t submission = 0;
    std::size_t itemIndex = 0;

    bool operator<(const SortKey& other) const {
        if (shader != other.shader) return shader < other.shader;
        if (material != other.material) return material < other.material;
        if (mesh != other.mesh) return mesh < other.mesh;
        if (distance != other.distance) return distance < other.distance;
        return submission < other.submission;
    }
};

// 编号从 1 开始，默认的 0 表示首次出现。
template<class T>
std::size_t firstUseRank(std::unordered_map<const T*, std::size_t>& ranks, const T* resource) {
    auto& rank = ranks[resource];
    if (!rank) rank = ranks.size();
    return rank;
}

// 各队列独立编号。Shader 沿用名称、宏列表的字典序，不能用哈希值或首次出现顺序替代。
void assignStateKeys(RenderItemView items, std::vector<SortKey>& keys) {
    const auto shaderLess = [](const ShaderHandle* a, const ShaderHandle* b) {
        const auto byName = a->name.compare(b->name);
        return byName ? byName < 0 : a->defines < b->defines;
    };
    std::map<const ShaderHandle*, std::size_t, decltype(shaderLess)> shaders(shaderLess);
    std::vector<const std::size_t*> ranks;
    ranks.reserve(items.size());

    // 地址只用来判断是否同一资源。按首次提交顺序编号，重开项目后等深片元仍以相同次序竞争。
    std::unordered_map<const void*, std::size_t> materials;
    std::unordered_map<const MeshResource*, std::size_t> meshes;
    materials.reserve(items.size());
    meshes.reserve(items.size());
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        keys[i].material = firstUseRank(materials, materialIdentity(item));
        keys[i].mesh = firstUseRank(meshes, item.meshResource.get());
        if (i && items[i - 1].sameShader(item))
            ranks.push_back(ranks.back());
        else
            ranks.push_back(&shaders.try_emplace(&item.shader(), 0).first->second);
    }
    // 字典构建完成后才确定序号。引用仅在本次编号期间有效，不随队列跨帧保存。
    std::size_t rank = 0;
    for (auto& shader : shaders) shader.second = rank++;
    for (std::size_t i = 0; i < items.size(); ++i) keys[i].shader = *ranks[i];
}

enum class DrawGroup { Opaque, Shadow, Transparent };

void sortItems(const RenderQueue& queue, RenderOrder& order, DrawGroup group) {
    if (order.size() < 2) return;
    const RenderItemView items{queue.items, order};
    std::vector<SortKey> keys(order.size());
    if (group != DrawGroup::Transparent) assignStateKeys(items, keys);
    for (std::size_t i = 0; i < order.size(); ++i) {
        keys[i].submission = i;
        keys[i].itemIndex = order[i];
        // 阴影顺序与相机无关。异常距离按零处理，避免 NaN 破坏排序所需的严格弱序。
        const float distance = items[i].cameraDistance;
        if (group != DrawGroup::Shadow && !std::isnan(distance))
            keys[i].distance = group == DrawGroup::Transparent ? -distance : distance;
    }
    if (std::is_sorted(keys.begin(), keys.end())) return;
    std::sort(keys.data(), keys.data() + keys.size());
    for (std::size_t i = 0; i < keys.size(); ++i) order[i] = keys[i].itemIndex;
}

} // 匿名命名空间结束

void RenderQueue::clear() {
    items.clear();
    shadowOrder.clear();
    shelterOrder.clear();
    skyboxOrder.clear();
    opaqueOrder.clear();
    transparentOrder.clear();
    stats = RenderStats();
    enableInstancing = false;
    executionStats.reset();
}

void RenderQueue::sort() {
    sortItems(*this, opaqueOrder, DrawGroup::Opaque);
    sortItems(*this, shadowOrder, DrawGroup::Shadow);
    sortItems(*this, transparentOrder, DrawGroup::Transparent);
}

NAMESPACE_END
