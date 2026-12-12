#include "SceneRendering.h"
#include "Scene.h"
#include <Renderer/Renderer.h>
#include <map>
#include <utility>

NAMESPACE_START

RenderFrameInput extractRenderFrameInput(Scene& scene) {
    scene.updateWorldTransforms();
    RenderFrameInput input;
    input.historyKey = scene.getInstanceId();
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
        const auto& meshes = node->getMeshes();
        for (std::size_t slot = 0; slot < meshes.size(); ++slot) {
            const auto& mesh = meshes[slot];
            if (!mesh || !mesh->resource) continue;
            RenderInstance instance;
            instance.key = InstanceKey{node->getId(), slot};
            instance.motionGeneration = node->motionGeneration();
            instance.meshResource = mesh->resource;
            instance.materialAsset = mesh->materialAsset;
            instance.materialInstance = mesh->materialInstance;
            instance.worldMatrix = world;
            instance.localBounds = mesh->localBounds;
            instance.supportsNormalMapping = mesh->hasTexCoords && mesh->hasTangents;
            instance.castShadows = mesh->castShadows;
            instance.receiveShadows = mesh->receiveShadows;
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
            pose->second->meshResource == instance.meshResource) {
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
                pose->second.geometry.lock() == instance.meshResource) {
                instance.previousWorldMatrix = pose->second.world;
            }
        }
    }

    auto frame = renderFrame(input, camera, options, true);
    if (frame.sceneVelocity || (options.usesShutterBlur() && frame.color)) {
        // 快门首帧可仅记录姿态，下一帧再生成速度。弱引用区分同槽更换几何。
        auto& poses = viewHistories_.at(options.viewId.slot).scenePoses.emplace();
        for (const auto& instance : input.instances) {
            poses.emplace(*instance.key, ScenePose{instance.worldMatrix, instance.meshResource, instance.motionGeneration});
        }
    }
    return frame;
}

NAMESPACE_END
