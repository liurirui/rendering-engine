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
        if (const auto* point = dynamic_cast<const PointLight*>(light.get())) {
            input.pointLights.push_back(point);
        }
    }
    for (const SceneNode* node : scene.getVisibleMeshNodes()) {
        const auto& meshes = node->getMeshes();
        for (std::size_t slot = 0; slot < meshes.size(); ++slot) {
            const auto& mesh = meshes[slot];
            if (!mesh || !mesh->resource) continue;
            RenderInstance instance;
            instance.key = InstanceKey{node->getId(), slot};
            instance.meshResource = mesh->resource;
            instance.materialAsset = mesh->materialAsset;
            instance.materialInstance = mesh->materialInstance;
            instance.worldMatrix = node->getTransform().worldMatrix();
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

    std::map<InstanceKey, const glm::mat4*> poses;
    for (const auto& instance : previous.instances) {
        if (!instance.key) continue;
        const auto entry = poses.emplace(*instance.key, &instance.worldMatrix);
        if (!entry.second) entry.first->second = nullptr; // Ambiguous host key.
    }
    for (auto& instance : current.instances) {
        const auto pose = poses.find(*instance.key);
        if (pose != poses.end() && pose->second) instance.previousWorldMatrix = *pose->second;
    }
    return current;
}

const Texture2D* Renderer::render(Scene& scene, Camera& camera, const RenderFrameOptions& options) {
    return renderFrame(scene, camera, options).color;
}

RenderedFrame Renderer::renderFrame(Scene& scene, const Camera& camera, const RenderFrameOptions& options) {
    return renderFrame(extractRenderFrameInput(scene), camera, options, true);
}

NAMESPACE_END
