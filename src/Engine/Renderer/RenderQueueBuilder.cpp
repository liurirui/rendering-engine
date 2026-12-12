#include "RenderQueueBuilder.h"

#include "RenderQueue.h"
#include "RenderFrameInput.h"
#include "MaterialSystem.h"
#include <Base/Camera.h>
#include <Assets/MaterialSchema.h>
#include <Assets/MeshResource.h>
#include <cmath>
#include <map>

NAMESPACE_START

namespace {

glm::vec4 normalizePlane(const glm::vec4& plane) {
    const float length = glm::length(glm::vec3(plane));
    return length > 0.0f ? plane / length : plane;
}

} // 匿名命名空间结束

Frustum::Frustum(const glm::mat4& viewProjection) {
    // 转置后每一列对应原矩阵的一行，可直接使用 row4 +/- rowN 提取六个裁剪平面。
    const glm::mat4 rows = glm::transpose(viewProjection);
    planes_[0] = normalizePlane(rows[3] + rows[0]); // 左侧
    planes_[1] = normalizePlane(rows[3] - rows[0]); // 右侧
    planes_[2] = normalizePlane(rows[3] + rows[1]); // 底部
    planes_[3] = normalizePlane(rows[3] - rows[1]); // 顶部
    planes_[4] = normalizePlane(rows[3] + rows[2]); // 近端
    planes_[5] = normalizePlane(rows[3] - rows[2]); // 远端
}

bool Frustum::intersects(const Bounds& bounds) const {
    if (!bounds.isValid()) {
        return true;
    }

    for (const glm::vec4& plane : planes_) {
        // 取沿平面法线方向最远的 AABB 顶点；若它仍在平面外，整个包围盒都不可见。
        const glm::vec3 positive(
            plane.x >= 0.0f ? bounds.max.x : bounds.min.x,
            plane.y >= 0.0f ? bounds.max.y : bounds.min.y,
            plane.z >= 0.0f ? bounds.max.z : bounds.min.z);
        if (glm::dot(glm::vec3(plane), positive) + plane.w < 0.0f) {
            return false;
        }
    }
    return true;
}

void RenderQueueBuilder::build(const RenderFrameInput& input, const CameraView& view, RenderQueue& output) const {
    output.clear();
    const Frustum frustum(view.viewProjection());
    // 同一实例也可能通过直接提交配合不同的基础资产，缓存键必须同时包含两者。
    using MaterialKey = std::pair<std::shared_ptr<const MaterialAsset>, std::shared_ptr<const MaterialInstance>>;
    std::map<MaterialKey, std::shared_ptr<const Material>> materials;

    for (const RenderInstance& instance : input.instances) {
        if (!instance.meshResource || !instance.meshResource->isValid()) continue;

        ++output.stats.submittedItems;
        RenderItem item;
        item.meshResource = instance.meshResource;
        item.materialAsset = instance.materialAsset;
        item.materialInstance = instance.materialInstance;
        item.worldMatrix = instance.worldMatrix;
        if (instance.key) item.previousWorldMatrix = instance.previousWorldMatrix;
        item.castShadows = instance.castShadows;
        item.receiveShadows = instance.receiveShadows;
        if (!item.materialAsset && item.materialInstance) item.materialAsset = item.materialInstance->baseMaterial;
        auto& snapshot = materials[{item.materialAsset, item.materialInstance}];
        if (!snapshot)
            snapshot = std::make_shared<const Material>(resolveMaterial(item.materialAsset.get(), item.materialInstance.get()));
        item.supportsNormalMapping = instance.supportsNormalMapping;
        item.transparent = snapshot->isTransparent();

        if (instance.localBounds.isValid()) {
            item.worldBounds = instance.localBounds.transformed(instance.worldMatrix);
            item.cameraDistance = glm::length(item.worldBounds.center() - view.position);
        }
        else {
            ++output.stats.invalidBoundsItems;
            item.cameraDistance = glm::length(glm::vec3(instance.worldMatrix[3]) - view.position);
        }

        const bool visible = frustum.intersects(item.worldBounds);
        const bool castsOpaqueShadow = item.castShadows && !item.transparent;
        if (visible || castsOpaqueShadow) {
            item.material = snapshot;
            item.shader = MaterialSystem::resolveShaderHandle(item.materialAsset.get(), *snapshot, item.supportsNormalMapping);
        }
        // 相机视野外的物体仍可能向画面内投影。
        if (castsOpaqueShadow) output.shadowCasters.push_back(item);
        if (!visible) {
            ++output.stats.culledItems;
            continue;
        }

        ++output.stats.visibleItems;
        output.stats.visibleTriangles += item.meshResource->indexCount() / 3;
        if (item.transparent) {
            output.transparentItems.push_back(item);
        }
        else {
            output.opaqueItems.push_back(item);
        }
    }

    output.sort();
    output.stats.shadowItems = static_cast<uint32_t>(output.shadowCasters.size());
    output.stats.opaqueItems = static_cast<uint32_t>(output.opaqueItems.size());
    output.stats.transparentItems = static_cast<uint32_t>(output.transparentItems.size());
}

NAMESPACE_END
