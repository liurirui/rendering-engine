#include "RenderQueueBuilder.h"

#include "RenderQueue.h"
#include "DeformationDraw.h"
#include "RenderFrameInput.h"
#include "MaterialSystem.h"
#include <Base/Camera.h>
#include <Base/Logger.h>
#include <Assets/AssetTypes.h>
#include <Assets/MaterialSchema.h>
#include <Assets/MeshResource.h>
#include <Scene/MeshPose.h>
#include <cmath>
#include <map>

NAMESPACE_START

namespace {

glm::vec4 normalizePlane(const glm::vec4& plane) {
    const float length = glm::length(glm::vec3(plane));
    return length > 0.0f ? plane / length : plane;
}

struct MaterialSnapshot {
    std::shared_ptr<const Material> value;
    std::vector<std::string> missing;
};

MaterialSnapshot snapshotFor(const RenderItem& item) {
    MaterialSnapshot result;
    auto material = resolveMaterial(item.materialAsset.get(), item.materialInstance.get());
    // 保留资产及实例中的原始选择。缺 UV1 时只在当前几何的快照中关闭该贴图。
    // 老网格无 UV0 时仍按原约定使用常量坐标，显式报告缺失属性。
    const auto check = [&](const char* slot, MaterialTexture& map, MaterialUV& uv) {
        if (item.meshResource->hasUV(uv.set) || (!map && uv == MaterialUV{})) return;
        result.missing.push_back(std::string(slot) + " UV" + std::to_string(uv.set));
        if (uv.set != 0) map.reset();
        else uv.scale = glm::vec2(0);
    };
    check("map.baseColor", material.diffuseMap, material.baseColorUV);
    check("map.normal", material.normalMap, material.normalUV);
    check("map.emissive", material.emissiveMap, material.emissiveUV);
    check("map.occlusion", material.aoMap, material.occlusionUV);
    check("map.specular", material.specularMap, material.specularUV);
    check("map.reflection", material.reflectionMap, material.reflectionUV);
    check("map.metallic", material.metallicMap, material.metallicUV);
    check("map.roughness", material.roughnessMap, material.roughnessUV);
    check("map.metallicRoughness", material.metallicRoughnessMap, material.metallicRoughnessUV);
    if (material.shadingModel == ShadingModel::Toon)
        check("map.toonFace", material.toonFaceMask, material.toonFaceUV);
    result.value = std::make_shared<const Material>(std::move(material));
    return result;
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

void RenderQueueBuilder::build(const RenderFrameInput& input, const CameraView& view, RenderQueue& output, RenderContext* context) const {
    output.clear();
    const Frustum frustum(view.viewProjection());
    // 同一实例也可能通过直接提交配合不同的基础资产，缓存键必须同时包含两者。
    using MaterialKey = std::tuple<std::shared_ptr<const MaterialAsset>, std::shared_ptr<const MaterialInstance>, bool, bool>;
    std::map<MaterialKey, MaterialSnapshot> materials;

    for (const RenderInstance& instance : input.instances) {
        if (!instance.meshResource || !instance.meshResource->isValid()) continue;
        const auto total = instance.meshResource->indexCount();
        const auto range = instance.range.value_or(MeshRange{0, static_cast<std::uint32_t>(total)});
        if (!range.indexCount || !range.valid(total)) continue;

        ++output.stats.submittedItems;
        RenderItem item;
        item.meshResource = instance.meshResource;
        item.range = range;
        item.geometryRevision = instance.geometryRevision;
        item.materialAsset = instance.materialAsset;
        item.materialInstance = instance.materialInstance;
        item.worldMatrix = instance.worldMatrix;
        if (instance.key && (instance.deformation || !instance.previousDeformation))
            item.previousWorldMatrix = instance.previousWorldMatrix;
        item.castShadows = instance.castShadows;
        item.receiveShadows = instance.receiveShadows;
        if (!item.materialAsset && item.materialInstance) item.materialAsset = item.materialInstance->baseMaterial;
        auto& entry = materials[{item.materialAsset, item.materialInstance,
            item.meshResource->hasUV(0), item.meshResource->hasUV(1)}];
        if (!entry.value) entry = snapshotFor(item);
        for (const auto& missing : entry.missing) {
            const auto object = instance.key ? "node=" + std::to_string(instance.key->node) +
                " slot=" + std::to_string(instance.key->submesh) :
                "draw=" + std::to_string(output.stats.submittedItems - 1);
            output.stats.missingUVs.push_back("world=" + std::to_string(input.historyKey) + " " + object + " " + missing);
        }
        const auto& snapshot = entry.value;
        item.supportsNormalMapping = instance.supportsNormalMapping;
        item.transparent = snapshot->isTransparent();
        auto bounds = instance.localBounds;
        const bool prepareShape = bool(instance.deformation) && context;
        if (prepareShape) {
            bounds = deformationBounds(*instance.deformation, bounds);
        }
        if (bounds.isValid()) {
            item.worldBounds = bounds.transformed(instance.worldMatrix);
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
            if (prepareShape) {
                if (item.shader.name != ShaderLibrary::DefaultLitShaderName()) {
                    Logger::Error("Shape and skin draws require a supported engine material. shader=" + item.shader.name);
                    continue;
                }
                const auto& source = instance.deformation->geometry;
                if (source && source->resource == instance.meshResource) {
                    const auto* previous = item.previousWorldMatrix ? instance.previousDeformation.get() : nullptr;
                    item.deformation = prepareDeformationDraw(*context, *instance.deformation, range, previous);
                }
                if (!item.deformation) {
                    Logger::Error("Cannot prepare shape or skin draw for the current mesh slot.");
                    continue;
                }
                item.deformationFrame = instance.deformation;
                if (!item.deformation->hasPreviousPose) item.previousWorldMatrix.reset();
                useDeformationDefines(item.shader, *item.deformation);
            }
        }
        // 相机视野外的物体仍可能向画面内投影。
        if (castsOpaqueShadow) output.shadowCasters.push_back(item);
        if (!visible) {
            ++output.stats.culledItems;
            continue;
        }

        ++output.stats.visibleItems;
        output.stats.visibleTriangles += item.range.indexCount / 3;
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
