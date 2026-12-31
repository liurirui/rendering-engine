#include "SceneExtraction.h"
#include <Scene/Scene.h>
#include <Assets/AssetTypes.h>
#include <Assets/MeshResource.h>
#include <cmath>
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
    else if (const auto* sun = dynamic_cast<const DirectionLight*>(&light)) {
        if (!input.directionalLight && sun->isActive()) input.directionalLight = sun;
    }
}

void applyWind(glm::mat4& world, float bend, const SceneMotion& motion) {
    const auto wind = motion.wind;
    if (!std::isfinite(wind.x) || !std::isfinite(wind.y)) return;
    // 波形采样点固定在树根，剪切高度轴使颜色、速度和阴影共享姿态，不改变场景变换。
    const glm::vec3 root(world[3]);
    const float t = std::isfinite(motion.seconds) ? motion.seconds : 0.f;
    const float sway = .65f * std::sin(1.8f * t - .24f * root.x - .17f * root.z) +
        .35f * std::sin(2.9f * t + .33f * root.z);
    world[1] += glm::vec4(wind.x, 0, wind.y, 0) * (sway * bend * glm::length(glm::vec3(world[1])));
}
}

RenderFrameInput extractRenderFrameInput(Scene& scene, SceneMotion motion) {
    const auto visibleNodes = scene.updateAndCollectVisibleRenderNodes();
    // 同一实例的多个材质槽常引用同一套骨架。复用仅限本次提取，下一帧重新读取动画和手工编辑。
    Scene::ModelMatrices modelMatrices;
    RenderFrameInput input;
    std::size_t slotCount = 0;
    for (const auto* node : visibleNodes) slotCount += node->getMeshes().size();
    input.instances.reserve(slotCount);
    input.historyKey = scene.getInstanceId();
    input.billboards = scene.billboards();
    input.meshEditRevision = scene.meshEditRevision();
    input.environmentHdrPath = scene.getEnvironmentHdrPath();
    std::shared_ptr<LightCollection> snapshots;
    for (const SceneNode* node : visibleNodes) {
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
            if (!mesh || !mesh->visible) continue;
            const auto& geometry = mesh->geometryAsset();
            if (!geometry || !geometry->resource) continue;
            if (mesh->range && (!mesh->range->indexCount || !mesh->range->valid(geometry->resource->indexCount()))) continue;
            RenderInstance instance;
            instance.key = InstanceKey{node->getId(), mesh->slotId()};
            instance.motionGeneration = node->motionGeneration();
            instance.meshResource = geometry->resource;
            instance.geometry = geometry;
            instance.range = mesh->range;
            instance.geometryRevision = mesh->geometryRevision;
            instance.materialAsset = mesh->effectiveMaterialAsset();
            instance.materialInstance = mesh->materialInstance();
            instance.worldMatrix = world;
            if (mesh->windBend > 0.f && std::isfinite(mesh->windBend)) {
                if (!geometry->deformation) instance.shelterHeightAxis = glm::vec3(world[1]);
                applyWind(instance.worldMatrix, mesh->windBend, motion);
            }
            instance.localBounds = mesh->localBounds;
            instance.supportsNormalMapping = geometry->hasTexCoords && geometry->hasTangents;
            instance.castShadows = mesh->castShadows;
            instance.receiveShadows = mesh->receiveShadows;
            instance.skybox = mesh->skybox;
            if (geometry->deformation) {
                instance.deformation = std::make_shared<const MeshDeformationFrame>(MeshDeformationFrame{
                    geometry, scene.meshPoseForMember(*node, *mesh, &modelMatrices)});
            }
            if (mesh->lod() == 0 && (!geometry->deformation ||
                (geometry->deformation->morphTargets.empty() && instance.deformation->pose))) {
                const auto* part = mesh->matchedPrimitive();
                if (part && part->levels.size() > 1 && part->levels[1].geometricError > 0.f)
                    instance.lodPrimitive = std::shared_ptr<const MeshPrimitive>(geometry, part);
            }
            input.instances.push_back(std::move(instance));
        }
    }
    input.lightLifetime = std::move(snapshots);
    return input;
}

RenderFrameInput extractRenderFrameInput(Scene& scene, const RenderFrameInput& previous, SceneMotion motion) {
    auto current = extractRenderFrameInput(scene, motion);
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

NAMESPACE_END
