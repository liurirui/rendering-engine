#include "SceneRendering.h"
#include "Scene.h"
#include <Assets/AssetTypes.h>
#include <Assets/MeshResource.h>
#include <Renderer/Renderer.h>
#include <map>
#include <utility>

NAMESPACE_START

RenderFrameInput extractRenderFrameInput(Scene& scene) {
    scene.updateWorldTransforms();
    RenderFrameInput input;
    input.historyKey = scene.getInstanceId();
    input.meshEditRevision = scene.meshEditRevision();
    input.environmentHdrPath = scene.getEnvironmentHdrPath();
    input.lightLifetime = scene.retainLights();
    input.directionalLight = scene.GetMainDirectionalLight();
    for (const auto& light : *input.lightLifetime) {
        if (const auto* spot = dynamic_cast<const SpotLight*>(light.get())) {
            input.spotLights.push_back(spot);
        } else if (const auto* point = dynamic_cast<const PointLight*>(light.get())) {
            input.pointLights.push_back(point);
        }
    }
    for (const SceneNode* node : scene.getVisibleRenderNodes()) {
        const auto& world = node->getTransform().worldMatrix();
        if (const auto& medium = node->getFogMedium()) input.fogMedia.push_back({*medium, world});
        for (const auto& mesh : node->getMeshes()) {
            if (!mesh || !mesh->visible || !mesh->resource) continue;
            if (mesh->range && (!mesh->range->indexCount || !mesh->range->valid(mesh->resource->indexCount()))) continue;
            RenderInstance instance;
            instance.key = InstanceKey{node->getId(), mesh->slotId()};
            instance.motionGeneration = node->motionGeneration();
            instance.meshResource = mesh->resource;
            instance.range = mesh->range;
            instance.geometryRevision = mesh->geometryRevision;
            instance.materialAsset = mesh->materialAsset;
            instance.materialInstance = mesh->materialInstance;
            instance.worldMatrix = world;
            instance.localBounds = mesh->localBounds;
            instance.supportsNormalMapping = mesh->hasTexCoords && mesh->hasTangents;
            instance.castShadows = mesh->castShadows;
            instance.receiveShadows = mesh->receiveShadows;
            const auto& geometry = mesh->geometryAsset();
            if (geometry && geometry->deformation) {
                instance.deformation = std::make_shared<const MeshDeformationFrame>(MeshDeformationFrame{
                    geometry, scene.modelMeshPose(*node, *mesh)});
            }
            input.instances.push_back(std::move(instance));
        }
    }
    return input;
}

RenderFrameInput extractRenderFrameInput(Scene& scene, const RenderFrameInput& previous) {
    auto current = extractRenderFrameInput(scene);
    if (previous.historyKey != current.historyKey) return current;

    std::map<InstanceKey, const RenderInstance*> poses;
    for (const auto& instance : previous.instances) {
        if (!instance.key) continue;
        const auto entry = poses.emplace(*instance.key, &instance);
        if (!entry.second) entry.first->second = nullptr; // 宿主提供的键存在歧义。
    }
    for (auto& instance : current.instances) {
        const auto pose = poses.find(*instance.key);
        if (pose != poses.end() && pose->second && pose->second->motionGeneration == instance.motionGeneration &&
            pose->second->meshResource == instance.meshResource && pose->second->range == instance.range &&
            pose->second->geometryRevision == instance.geometryRevision) {
            instance.previousWorldMatrix = pose->second->worldMatrix;
        }
    }
    return current;
}

const Texture2D* Renderer::render(Scene& scene, Camera& camera, const RenderFrameOptions& options) {
    return renderFrame(scene, camera, options).color;
}

RenderedFrame Renderer::renderFrame(Scene& scene, const Camera& camera, const RenderFrameOptions& options) {
    auto input = extractRenderFrameInput(scene);
    const auto previous = viewHistories_.find(options.viewId.slot);
    if ((options.needsSceneVelocity() || options.usesShutterBlur()) && previous != viewHistories_.end() && previous->second.viewId == options.viewId &&
        previous->second.worldKey == input.historyKey && previous->second.hasSubmittedHistory() && previous->second.scenePoses) {
        const auto& poses = *previous->second.scenePoses;
        for (auto& instance : input.instances) {
            const auto pose = poses.find(*instance.key);
            if (pose != poses.end() && pose->second.motionGeneration == instance.motionGeneration &&
                pose->second.geometry.lock() == instance.meshResource && pose->second.range == instance.range &&
                pose->second.geometryRevision == instance.geometryRevision) {
                instance.previousWorldMatrix = pose->second.world;
            }
        }
    }

    auto frame = renderFrame(input, camera, options, true);
    if (frame.sceneVelocity || (options.usesShutterBlur() && frame.color)) {
        // 快门首帧可仅记录姿态。范围和版本按值保存，避免从同一资源回读到更新后的状态。
        auto& poses = viewHistories_.at(options.viewId.slot).scenePoses.emplace();
        for (const auto& instance : input.instances) {
            poses.emplace(*instance.key, ScenePose{instance.worldMatrix, instance.meshResource, instance.motionGeneration,
                instance.range, instance.geometryRevision});
        }
    }
    return frame;
}

NAMESPACE_END
