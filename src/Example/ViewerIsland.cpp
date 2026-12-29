#include "ViewerScene.h"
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
        return node;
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
    // 天空包围整座岛。让点击背景能清空选区，仍可从层级面板选中天空。
    attach(sky, "viewer:windtide/sky", "晴空")->setPickable(false);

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
    sun.directionalShadow.cascadeCount = 4;
    sun.directionalShadow.splitLambda = .90f;
    sun.directionalShadow.maxDistance = 301.f;
    sun.directionalShadow.filter = DirectionalShadowFilter::PCF5x5;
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
}

} // 命名空间 realtimerenderingengine
