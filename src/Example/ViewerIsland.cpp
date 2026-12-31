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
#include <string_view>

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
    mesh.material->shader.defines = {variant, "MATERIAL_VIEW_ENVIRONMENT"};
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
    sky.material->shader.defines.emplace_back("MATERIAL_NO_SURFACE_LIGHTING");
    constexpr float halfSize = 515.f;
    const glm::mat3 axes(halfSize);
    for (int i = 0; i < 3; ++i) {
        const vec3 u = axes[(i + 1) % 3], v = axes[(i + 2) % 3];
        const vec3 p = axes[i];
        addSurfaceQuad(sky, p-u-v, p+u-v, p+u+v, p-u+v);
        addSurfaceQuad(sky, -p-u-v, -p-u+v, -p+u+v, -p+u-v);
    }
    // 保留原网格和项目指纹。顶点只提供天空方向，点击背景仍能清空选区。
    auto* skyNode = attach(sky, "viewer:windtide/sky", "晴空");
    skyNode->getMeshes().front()->skybox = true;
    skyNode->setPickable(false);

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

// 只在示例里识别两套演出资源的材质槽，保留模型自带的贴图、遮罩和双面设置。
void applyStageMaterials(const SceneNode& node, bool toon) {
    for (const auto& mesh : node.getMeshes()) {
        const auto source = mesh->effectiveMaterialAsset();
        if (!source) continue;
        const std::string_view name = source->name;
        const bool face = name == "02 脸" || name == "01 颜" || name == "02 颜2" || name == "03 二重";
        const bool skin = face || name == "03 皮肤" || name == "21 肌";
        const bool eyes = name == "04 眼睛" || name == "09 目" || name == "10 星目";
        const bool sclera = name == "01 眼白" || name == "08 白目";
        const bool hair = name == "05 头发" || name == "11 髮" || name == "12 髮2";
        MaterialOverrides look;
        const auto set = [&](const char* field, const MaterialValue& value) {
            if (!look.set(field, value)) throw std::runtime_error(std::string("Invalid plaza material field: ") + field);
        };
        if (skin) set("baseColor", toon ? vec3(.79f, .66f, .628f) : vec3(.71f, .556f, .512f));
        if (sclera) set("baseColor", vec3(.73f, .715f, .69f));
        if (name == "08 袜子") set("baseColor", vec3(.57f, .58f, .65f));
        if (toon) {
            // 让面部的明暗过渡跨过鼻翼和唇缘，衣物仍保留较窄的色阶。
            set("shadingModel", ShadingModel::Toon);
            set("toon.light", skin ? vec3(.284f, .26f, .25f) : vec3(.26f, .263f, .28f));
            set("toon.shadow", skin ? vec3(.176f, .14f, .165f) : vec3(.092f, .093f, .139f));
            set("toon.highlight", vec3(hair ? .024f : eyes ? .033f : .001f));
            set("toon.highlightThreshold", hair ? .91f : .96f);
            set("toon.rim", skin ? vec3(.015f, .013f, .015f) : vec3(.035f, .049f, .073f));
            set("toon.rimThreshold", .77f);
            set("toon.halfLambert", skin || eyes || sclera);
            set("toon.threshold", skin ? .46f : .29f);
            set("toon.feather", face ? .24f : .083f);
        } else if (eyes) {
            set("roughness", .21f);
            set("clearcoat", .7f);
            set("clearcoatRoughness", .13f);
        } else if (sclera) {
            set("roughness", .38f);
        } else if (hair) {
            set("roughness", .49f);
        } else if (skin) {
            set("roughness", face ? .61f : .72f);
        }
        if (!look.empty()) mesh->publishMaterialOverrides(std::move(look));
    }
    for (const auto& child : node.getChildren()) applyStageMaterials(*child, toon);
}

} // 匿名命名空间

void addIslandPerformers(ViewerProject& project) {
    // GLB 自带蒙皮和循环动作。站位以广场铺地为基准，纵向偏移抵消各自鞋底的局部高度。
    const vec3 stage(4.f, 31.2f, -75.5f);
    struct Portrait {
        vec3 offset;
        float yaw;
    };
    struct Performer {
        const char* path;
        vec3 offset;
        double startSeconds;
        Portrait portrait;
    };
    // 两人前后错开，减少斜阳下长投影的重叠。特写从各自站位出发，避开背景门前的人物。
    const Performer cast[] = {
        {"resources/objects/yuanshen/animated/Venti.glb", {-.79f, .00537f, .18f}, 1.47, {{.28f, 1.50f, 1.03f}, -105.f}},
        {"resources/objects/yuanshen/animated/Furina.glb", {.79f, -.0093f, -.18f}, .08, {{-.32f, 1.538f, 1.15f}, -74.f}}
    };
    auto& session = project.session;
    auto& doc = session.document();
    std::vector<SceneNode::Id> actors;
    std::vector<Portrait> portraits;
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
        applyStageMaterials(*root, session.sceneEntry().kind == ViewerSceneKind::Windtide);
        actors.push_back(id);
        portraits.push_back({role.offset + role.portrait.offset, role.portrait.yaw});
    }
    if (actors.empty()) return;
    const auto group = doc.createGroup("风祷广场·演出");
    if (!group || !doc.reparent(actors, group, ProjectDocument::Keep::Local))
        throw std::runtime_error("Cannot group plaza performers.");

    // 追加机位，保留模板原有的机位编号和启动视角。
    auto& views = doc.cameras();
    const auto original = views.active();
    const auto addView = [&](vec3 offset, float yaw, float pitch, float fov) {
        auto& camera = session.camera();
        camera.setPosition(stage + offset);
        camera.setOrientation(yaw, pitch);
        camera.setVerticalFov(fov);
        if (!views.add()) throw std::runtime_error("Cannot add plaza camera.");
    };
    addView({0, 1.04f, 3.64f}, -90.f, -1.8f, 35.f);
    for (const auto& portrait : portraits) addView(portrait.offset, portrait.yaw, 0.f, 37.f);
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
