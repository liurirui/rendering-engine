#include "ShadowTileCache.h"
#include <Scene/MeshPose.h>
#include <Renderer/RenderQueue.h>
#include <Renderer/RenderQueueBuilder.h>
#include <RHI/RenderContext.h>
#include <utility>

NAMESPACE_START

namespace {

template<class Stored, class Current>
bool sameResource(const std::weak_ptr<const Stored>& stored, const std::shared_ptr<Current>& current) {
    // 同时验证控制块和对象地址。资源销毁后，即使分配器复用了原地址也必须失效。
    return !stored.owner_before(current) && !current.owner_before(stored) && stored.lock().get() == current.get();
}

bool sameDeformation(const std::shared_ptr<const MeshDeformationFrame>& left,
    const std::shared_ptr<const MeshDeformationFrame>& right) {
    if (left == right) return true;
    return left && right && left->geometry == right->geometry && left->pose && right->pose &&
        left->pose->joints == right->pose->joints && left->pose->morphWeights == right->pose->morphWeights;
}

} // 匿名命名空间结束

bool ShadowCasterContent::matches(const RenderItem& item) const {
    const auto& material = *item.material;
    if (worldMatrix != item.worldMatrix || doubleSided != material.doubleSided ||
        !(range == item.range) || geometryRevision != item.geometryRevision ||
        !sameResource(mesh, item.meshResource) || masked != (material.alphaMode == MaterialAlphaMode::Mask))
        return false;
    if (!sameDeformation(deformation, item.deformationFrame) ||
        deformationShaderRevision != item.deformationShadowRevision ||
        !sameResource(deformationShader, item.deformationShadowShader) ||
        (item.deformation && !item.deformationShadowRevision)) return false;
    if (!masked) return true;
    if (opacity != material.opacity || alphaCutoff != material.alphaCutoff) return false;
    if (!material.hasDiffuseMap()) return sameResource(mask, std::shared_ptr<const Texture2D>{});
    return maskUV == material.baseColorUV && sameResource(mask, material.diffuseMap);
}

ShadowTileContent describeShadowTile(const ShadowAtlasTile& view, const RenderQueue& queue) {
    ShadowTileContent content;
    content.view = view;
    content.casters.reserve(queue.shadowOrder.size());
    const Frustum frustum(view.clipFromWorld);
    for (const auto index : queue.shadowOrder) {
        const auto& item = queue.items[index];
        if (!item.meshResource || !item.material || !frustum.intersects(item.worldBounds)) continue;
        const Material& material = *item.material;
        ShadowCasterContent caster;
        caster.mesh = item.meshResource;
        caster.range = item.range;
        caster.geometryRevision = item.geometryRevision;
        caster.worldMatrix = item.worldMatrix;
        caster.doubleSided = material.doubleSided;
        caster.deformation = item.deformationFrame;
        caster.deformationShader = item.deformationShadowShader;
        caster.deformationShaderRevision = item.deformationShadowRevision;
        if (item.deformation && !caster.deformationShaderRevision) content.reusable = false;
        caster.masked = material.alphaMode == MaterialAlphaMode::Mask;
        if (caster.masked) {
            caster.opacity = material.opacity;
            caster.alphaCutoff = material.alphaCutoff;
            if (material.hasDiffuseMap()) {
                caster.mask = material.diffuseMap;
                caster.maskUV = material.baseColorUV;
                const auto writable = TextureUsage::ColorAttachment | TextureUsage::DepthStencilAttachment |
                    TextureUsage::Storage | TextureUsage::ResolveDestination | TextureUsage::TransferDestination;
                if (hasUsage(material.diffuseMap->desc().usage, writable)) content.reusable = false;
            }
        }
        content.casters.push_back(std::move(caster));
    }
    return content;
}

bool ShadowTileCache::canPreserve(glm::ivec2 tileExtent, int columns, std::uint64_t programRevision) const {
    // Vulkan 的深度命令录制成功后仍可能尚未提交，即时后端没有提交凭据。
    return programRevision != 0 && programRevision_ == programRevision && tileExtent_ == tileExtent && columns_ == columns &&
        (!submission_ || submission_->submitted);
}

bool ShadowTileCache::matches(const ShadowAtlasTile& view, const RenderQueue& queue) const {
    const auto& cached = tiles_[view.index];
    if (!cached || !cached->reusable || view.clipFromWorld != cached->view.clipFromWorld ||
        view.perspectiveDepthScale != cached->view.perspectiveDepthScale) return false;

    // 对命中帧就地核对绘制顺序，不重新分配投影体数组或复制弱引用。
    const Frustum frustum(view.clipFromWorld);
    auto next = cached->casters.begin();
    for (const auto index : queue.shadowOrder) {
        const auto& item = queue.items[index];
        if (!item.meshResource || !item.material || !frustum.intersects(item.worldBounds)) continue;
        if (next == cached->casters.end() || !next->matches(item)) return false;
        ++next;
    }
    return next == cached->casters.end();
}

void ShadowTileCache::publish(std::vector<ShadowTileContent> refreshed, glm::ivec2 tileExtent, int columns,
    std::uint64_t programRevision, std::shared_ptr<const FrameSubmission> submission) {
    for (auto& tile : refreshed) tiles_[tile.view.index] = std::move(tile);
    tileExtent_ = tileExtent;
    columns_ = columns;
    programRevision_ = programRevision;
    submission_ = std::move(submission);
}

void ShadowTileCache::clear() {
    *this = ShadowTileCache{};
}

NAMESPACE_END
