#include "ViewerScene.h"
#include "OutdoorFoliage.h"
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Assets/MeshResource.h>
#include <Engine/Scene/Scene.h>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>

namespace realtimerenderingengine {
namespace {
using glm::vec3;

vec3 radial(float angle) { return {std::sin(angle),0,std::cos(angle)}; }

SceneNode* district(Scene& scene, const char* name) {
    auto root = std::make_unique<SceneNode>(name);
    auto* result = root.get();
    if (!scene.attach(std::move(root))) throw std::runtime_error("Cannot attach island district");
    return result;
}

void placeLight(Scene& scene, const std::string& name, vec3 p, const SceneLight& light) {
    auto node = std::make_unique<SceneNode>(name);
    node->getTransform().setLocalPosition(p);
    node->setLight(light);
    if (!scene.attach(std::move(node))) throw std::runtime_error("Cannot attach island light");
}

MeshAsset environmentSurface(const char* name, vec3 color, const char* variant) {
    MeshAsset mesh;
    mesh.name = name;
    mesh.hasNormals = true;
    mesh.material = std::make_shared<MaterialAsset>();
    mesh.material->name = name;
    mesh.material->shader.defines = {variant};
    auto& surface = mesh.material->material;
    surface.workflow = MaterialWorkflow::MetallicRoughness;
    surface.doubleSided = true;
    surface.diffuseColor = color;
    surface.ambientColor = {.38f, .44f, .54f};
    surface.roughness = .82f;
    return mesh;
}

void addSurfaceQuad(MeshAsset& mesh, vec3 a, vec3 b, vec3 c, vec3 d) {
    const auto normal = glm::normalize(glm::cross(b - a, c - a));
    const auto first = static_cast<unsigned>(mesh.vertices.size());
    for (const auto& position : {a, b, c, d})
        mesh.vertices.push_back({position, normal});
    mesh.indices.insert(mesh.indices.end(), {first, first + 1, first + 2, first + 2, first + 3, first});
}

// 城区、远山和湖床随外部模型导入。天空和水面单独挂接，使用各自的着色器变体。
void addEnvironmentSurfaces(Scene& scene, AssetManager& assets, bool pbrEnvironment) {
    auto* parent = district(scene, "湖区 · 天际与山脉");
    const auto attach = [&](MeshAsset& asset, const char* key, const char* nodeName) {
        if (pbrEnvironment) asset.material->shader.defines.emplace_back("MATERIAL_OUTDOOR_IBL");
        auto* node = attachViewerMesh(scene, assets, asset, key, false);
        if (!node || !scene.reparent(node, parent))
            throw std::runtime_error("Cannot attach island environment surface");
        node->SetName(nodeName);
    };

    MeshAsset sky = environmentSurface("日照天空", { .1f, .5f, .9f }, "MATERIAL_OUTDOOR_SKY");
    constexpr float halfSize = 515.f;
    const glm::mat3 axes(halfSize);
    for (int i = 0; i < 3; ++i) {
        const vec3 u = axes[(i + 1) % 3], v = axes[(i + 2) % 3];
        const vec3 p = axes[i];
        addSurfaceQuad(sky, p-u-v, p+u-v, p+u+v, p-u+v);
        addSurfaceQuad(sky, -p-u-v, -p-u+v, -p+u+v, -p+u-v);
    }
    attach(sky, "viewer:windtide/sky", "晴空");

    MeshAsset water = environmentSurface("翡翠湖水", { .018f, .455f, .64f }, "MATERIAL_LAKE");
    auto& surface = water.material->material;
    surface.alphaMode = MaterialAlphaMode::Blend;
    surface.opacity = 1.f;
    surface.transmission = .57f;
    surface.transmissionThickness = .36f;
    surface.refractiveIndex = 1.333f;
    surface.transmissionAbsorption = { .55f, .1f, .035f };
    surface.roughness = .21f;
    addSurfaceQuad(water, {-410,0,410}, {410,0,410}, {410,0,-410}, {-410,0,-410});
    attach(water, "viewer:windtide/lake", "碧风湖 · 水面");
}

void addEveningSun(Scene& scene, vec3 direction, vec3 color, float intensity) {
    SceneLight sun;
    sun.type = LightType::Direction;
    sun.direction = glm::normalize(direction);
    sun.color = color;
    sun.intensity = intensity;
    sun.castShadows = true;
    sun.directionalShadow.width = sun.directionalShadow.height = 2048;
    sun.directionalShadow.cascadeCount = 3;
    sun.directionalShadow.splitLambda = .37f;
    sun.directionalShadow.maxDistance = 265.f;
    placeLight(scene, "斜阳 · 主光",{-15,48,24},sun);
}

} // 匿名命名空间

void addHarborEnvironment(Scene& scene, AssetManager& assets, ViewerSceneKind kind) {
    const bool pbrEnvironment = kind == ViewerSceneKind::WindtidePbr;
    addEnvironmentSurfaces(scene, assets, pbrEnvironment);
    scene.setEnvironmentHdrPath(pbrEnvironment ? "resources/objects/windtide/Lakeside.hdr"
                                              : "resources/objects/windtide/Environment.hdr");
    addEveningSun(scene, {-.62f,-.86f,-.54f}, {1.f,.841f,.662f}, 5.75f);
    SceneLight lamp;
    lamp.color = {1.f,.445f,.105f};
    lamp.intensity = 8.4f;
    lamp.range = 7.5f;
    lamp.attenuationModel = LocalLightAttenuationModel::InverseSquare;
    int index = 0;
    for (float z : {10.f,20.f,29.f,42.f,61.f,72.f,83.f,94.f,105.f}) {
        const float offset = z <= 20 ? 9.5f : z <= 42 ? 4.48f : 3.81f;
        for (int sign : {-1,1})
            placeLight(scene, "琥珀灯光 " + std::to_string(++index), {16 + sign*offset,6.59f,z}, lamp);
    }

    OutdoorFoliage plants;
    auto* group = district(scene, "岸林与高地花园");
    int count = 0;
    const auto grove = [&](vec3 origin, vec3 step, int trees, float size) {
        for (int i = 0; i < trees; ++i) {
            const float turn = count*2.39996f;
            const auto base = origin + float(i)*step + .76f*radial(turn);
            const auto kind = i%3 ? OutdoorPlant::Deciduous : OutdoorPlant::Pine;
            auto* node = plants.add(scene, assets, kind, base, size*(1.f+.24f*std::sin(turn)), turn);
            if (!node || !scene.reparent(node, group)) throw std::runtime_error("Could not attach harbor tree");
            node->SetName("岸树 " + std::to_string(++count));
        }
    };
    grove({-73,3.5f,-21}, {1,0,3.85f}, 7, 1.4f);
    grove({-59,3.5f,19}, {3.4f,0,1.9f}, 6, 1.1f);
    grove({-14,3.5f,40}, {3.3f,0,1.65f}, 7, 1.14f);
    grove({2,3.5f,54}, {1.85f,0,1.42f}, 4, .93f);
    grove({30,3.5f,56}, {3.3f,0,-1.9f}, 9, 1.02f);
    grove({58,3.5f,40}, {.4f,0,-3.5f}, 6, .88f);
    grove({69,3.5f,-2}, {.8f,0,-3.06f}, 5, 1.23f);
    grove({-51,11,-5}, {2.52f,0,.8f}, 4, 1.08f);
    grove({-35,11,-15}, {2.6f,0,0}, 4, 1.14f);
    grove({-16,11,-16}, {3,0,0}, 5, 1.07f);
    grove({-38,21,-24}, {2.3f,0,-.52f}, 4, 1.12f);
    grove({-14,21,-25}, {2.3f,0,-1}, 4, 1.15f);
    grove({-46,3.5f,-57}, {4.4f,0,-1.8f}, 6, 1.28f);
}

} // 命名空间 realtimerenderingengine
