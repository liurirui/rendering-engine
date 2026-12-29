#include "ViewerScene.h"
#include "ViewerProjects.h"
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Assets/MeshResource.h>
#include <Engine/Base/Logger.h>
#include <Engine/Scene/Scene.h>
#include <cmath>
#include <filesystem>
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

// 只覆盖实例的色阶，保留模型的纹理、遮罩和双面设置。
void applyStageToon(const SceneNode& node) {
    for (const auto& mesh : node.getMeshes()) {
        MaterialOverrides look;
        if (!look.set("shadingModel", ShadingModel::Toon) ||
            !look.set("toon.light", vec3(.277f, .259f, .248f)) ||
            !look.set("toon.shadow", vec3(.091f, .076f, .097f)) ||
            !look.set("toon.highlight", vec3(.002f)) ||
            !look.set("toon.rim", vec3(.038f, .041f, .060f)) ||
            !look.set("toon.threshold", .235f) || !look.set("toon.feather", .25f) ||
            !look.set("toon.rimThreshold", .77f))
            throw std::runtime_error("Cannot prepare the plaza material.");
        mesh->publishMaterialOverrides(std::move(look));
    }
    for (const auto& child : node.getChildren()) applyStageToon(*child);
}

} // 匿名命名空间

void addIslandPerformers(ViewerProject& project) {
    // GLB 自带蒙皮和循环动作。站位以广场铺地为基准，纵向偏移抵消各自鞋底的局部高度。
    const vec3 stage(4.f, 31.2f, -75.5f);
    struct Performer {
        const char* path;
        vec3 offset;
        double startSeconds;
        vec3 portrait;
    };
    const Performer cast[] = {
        {"resources/objects/yuanshen/animated/Venti.glb", {-.79f, .00537f, 0}, 1.47, {-.79f, 1.505f, 1.03f}},
        {"resources/objects/yuanshen/animated/Furina.glb", {.79f, -.0093f, 0}, .08, {.79f, 1.529f, 1.15f}}
    };
    auto& session = project.session;
    auto& doc = session.document();
    std::vector<SceneNode::Id> actors;
    std::vector<vec3> portraits;
    for (const auto& role : cast) {
        if (!std::filesystem::exists(std::filesystem::u8path(project.assets.resolvePath(role.path)))) continue;
        const auto model = project.assets.loadModelAsset(role.path);
        if (!model || model->animations.empty() || model->animations.front().durationSeconds <= role.startSeconds) {
            Logger::Warn(std::string("Missing playable plaza animation: ") + role.path);
            continue;
        }
        const auto id = doc.addModel(*model);
        auto* root = session.scene().findNode(id);
        ModelPlaybackState playback;
        playback.sample.first = ModelClipSample{0, role.startSeconds};
        playback.playing = true;
        if (!root || !session.scene().setModelPlayback(id, playback))
            throw std::runtime_error(std::string("Cannot place plaza performer: ") + role.path);
        root->getTransform().setLocalPosition(stage + role.offset);
        if (session.sceneEntry().kind == ViewerSceneKind::Windtide) applyStageToon(*root);
        actors.push_back(id);
        portraits.push_back(role.portrait);
    }
    if (actors.empty()) return;
    const auto group = doc.createGroup("风祷广场·演出");
    if (!group || !doc.reparent(actors, group, ProjectDocument::Keep::Local))
        throw std::runtime_error("Cannot group plaza performers.");

    // 追加机位，保留模板原有的机位编号和启动视角。
    auto& views = doc.cameras();
    const auto original = views.active();
    const auto addView = [&](vec3 offset, float pitch, float fov) {
        auto& camera = session.camera();
        camera.setPosition(stage + offset);
        camera.setOrientation(-90.f, pitch);
        camera.setVerticalFov(fov);
        if (!views.add()) throw std::runtime_error("Cannot add plaza camera.");
    };
    addView({0, 1.04f, 3.64f}, -1.8f, 35.f);
    for (const auto& portrait : portraits) addView(portrait, 0.f, 37.f);
    if (!views.select(original)) throw std::runtime_error("Cannot restore island camera.");
    // 以上是新文档的初始内容，用户的第一笔撤销不应拆掉场景。
    doc.history().clear();
    doc.history().markSaved();
}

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
