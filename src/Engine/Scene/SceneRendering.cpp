#include "SceneRendering.h"
#include "Scene.h"
#include <Assets/AssetTypes.h>
#include <Assets/MeshResource.h>
#include <Renderer/Renderer.h>
#include <chrono>
#include <map>
#include <utility>

NAMESPACE_START

namespace {
std::unique_ptr<Light> snapshotLight(const SceneNode& node) {
    const auto& source = *node.getLight();
    if (!source.enabled) return {};
    const auto direction = node.worldLightDirection();
    if (source.type == LightType::Direction) {
        if (!direction) return {};
        auto sun = std::make_unique<DirectionLight>(*direction, source.color, source.intensity);
        sun->shadowSettings = source.directionalShadow;
        if (!source.castShadows) sun->shadowSettings.width = sun->shadowSettings.height = 0;
        return sun;
    }
    const auto position = glm::vec3(node.getTransform().worldMatrix()[3]);
    if (glm::any(glm::isnan(position)) || glm::any(glm::isinf(position))) return {};
    std::unique_ptr<PointLight> light;
    if (source.type == LightType::Spot) {
        if (!direction) return {};
        auto spot = std::make_unique<SpotLight>(position, *direction, source.color, source.intensity);
        spot->setCone(source.innerAngle, source.outerAngle);
        light = std::move(spot);
    } else if (source.type == LightType::Point) {
        light = std::make_unique<PointLight>(position, source.color, source.intensity);
    } else return {};
    light->setRange(source.range);
    light->castShadows = source.castShadows;
    if (source.attenuationModel == LocalLightAttenuationModel::InverseSquare)
        light->setIntensityCandela(source.intensity);
    else
        light->setAttenuation(source.attenuation.x, source.attenuation.y, source.attenuation.z);
    return light;
}

void appendLight(RenderFrameInput& input, const Light& light) {
    if (const auto* spot = dynamic_cast<const SpotLight*>(&light)) input.spotLights.push_back(spot);
    else if (const auto* point = dynamic_cast<const PointLight*>(&light)) input.pointLights.push_back(point);
    else if (!input.directionalLight) input.directionalLight = dynamic_cast<const DirectionLight*>(&light);
}
}

RenderFrameInput extractRenderFrameInput(Scene& scene) {
    scene.updateWorldTransforms();
    RenderFrameInput input;
    input.historyKey = scene.getInstanceId();
    input.meshEditRevision = scene.meshEditRevision();
    input.environmentHdrPath = scene.getEnvironmentHdrPath();
    input.lightLifetime = scene.retainLights();
    for (const auto& light : *input.lightLifetime) appendLight(input, *light);
    std::shared_ptr<LightCollection> snapshots;
    for (const SceneNode* node : scene.getVisibleRenderNodes()) {
        if (node->getLight()) {
            if (auto light = snapshotLight(*node)) {
                if (!snapshots) snapshots = std::make_shared<LightCollection>();
                appendLight(input, *light);
                snapshots->push_back(std::move(light));
            }
        }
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
    input.nodeLightLifetime = std::move(snapshots);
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
            instance.previousDeformation = pose->second->deformation;
        }
    }
    return current;
}

const Texture2D* Renderer::render(Scene& scene, Camera& camera, const RenderFrameOptions& options) {
    return renderFrame(scene, camera, options).color;
}

RenderedFrame Renderer::renderFrame(Scene& scene, const Camera& camera, const RenderFrameOptions& options,
    GraphProfiler* profiler) {
    const auto start = std::chrono::steady_clock::now();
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
                instance.previousDeformation = pose->second.deformation;
            }
        }
    }

    const auto duration = std::chrono::steady_clock::now() - start;
    auto frame = renderFrame(input, camera, options, true, profiler);
    frame.extractionMs = std::chrono::duration<double, std::milli>(duration).count();
    return frame;
}

NAMESPACE_END
