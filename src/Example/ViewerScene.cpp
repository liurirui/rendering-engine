#include "ViewerScene.h"

#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Base/Logger.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Assets/MeshResource.h>
#include <Engine/Renderer/RenderFrameOptions.h>
#include <glm/gtc/constants.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace realtimerenderingengine {
void addGalleryLighting(Scene& scene) {
    using glm::vec3;
    const vec3 pivot(0, 1.74f, 0);
    const auto light = [&](const char* name, vec3 position, vec3 target, vec3 color,
        float power, float inner, float outer) {
        auto node = std::make_unique<SceneNode>(name);
        node->getTransform().setLocalPosition(position);
        SceneLight l;
        l.type = LightType::Spot;
        l.direction = glm::normalize(target - position);
        l.color = color;
        l.intensity = power;
        l.innerAngle = inner;
        l.outerAngle = outer;
        l.range = 13.f;
        l.castShadows = true;
        node->setLight(l);
        if (!scene.attach(std::move(node))) throw std::runtime_error("Cannot attach gallery light");
    };
    light("展台主光",{-2.3f,5.8f,2.1f},{0,1.f,0},{1,.75f,.48f},15.f,10.f,18.f);
    light("斜窗暖光",{-3.25f,3.97f,-3.91f},{1.85f,-.22f,.47f},{1,.608f,.22f},188.f,3.3f,7.5f);
    light("冷调轮廓",{2.5f,3.5f,-2.f},pivot,{.21f,.54f,1.f},15.f,11.f,24.f);
    light("穹壁洗光",{-.4f,.2f,-3.72f},{0,2.9f,-4.41f},{.04f,.29f,1.f},5.f,12.f,38.f);
    auto fog = std::make_unique<SceneNode>("室内微尘");
    fog->getTransform().setLocalPosition({0,2.4f,-.5f});
    fog->getTransform().setLocalScale({5,3,3.4f});
    fog->setFogMedium(FogMedium{FogMediumShape::Box,.016f,{.84f,.89f,.96f},.18f,6.f,
        FogDensityProfile{.16f,vec3(0),0}});
    if (!scene.attach(std::move(fog))) throw std::runtime_error("Cannot attach gallery haze");
    scene.setEnvironmentHdrPath("resources/textures/hdr/newport_loft.hdr");
}

SceneNode* attachViewerMesh(Scene& scene, AssetManager& assets, const MeshAsset& asset,
    const char* key, bool castShadows) {
    const auto geometry = assets.loadProceduralMesh(key, asset);
    if (!geometry) return nullptr;

    auto node = std::make_unique<SceneNode>(asset.name);
    auto mesh = Mesh::fromAsset(geometry);
    if (!mesh) return nullptr;
    mesh->castShadows = castShadows;
    // 几何缓存不持有示例材质。每个槽单独发布自己的初始绑定。
    mesh->publishSourceMaterial(asset.material, nullptr);
    auto* result = node.get();
    node->addMesh(std::move(mesh));
    return scene.attach(std::move(node)) ? result : nullptr;
}

const std::array<ViewerSceneEntry, 15>& viewerScenes() {
    // 命令行名称和项目预设键均独立于显示标题与菜单顺序。
    static constexpr std::array<ViewerSceneEntry, 15> entries{{
        {ViewerSceneKind::Orrery, "orrery", "Celestial gallery", "viewer-orrery",
            nullptr, "70b5b9cace46c60720b74762dfd71cec", "resources/levels/Orrery.renderproj"},
        {ViewerSceneKind::Windtide, "windtide", "Windtide Island", "viewer-harbor",
            nullptr, nullptr, "resources/levels/Windtide.renderproj"},
        {ViewerSceneKind::WindtidePbr, "windtide-pbr", "Windtide Island · PBR", "viewer-harbor-pbr",
            nullptr, nullptr, "resources/levels/WindtidePbr.renderproj"},
        {ViewerSceneKind::Showroom, "showroom", "Automotive studio", "viewer-showroom",
            nullptr, nullptr, "resources/levels/Showroom.renderproj"},
        {ViewerSceneKind::PbrGrid, "pbr", "PBR material spheres", "viewer-5"},
        {ViewerSceneKind::LocalFog, "local-fog", "Local fog", "viewer-8"},
        {ViewerSceneKind::LightShaft, "light-shaft", "Spotlight shaft", "viewer-shaft"},
        {ViewerSceneKind::Temporal, "motion", "Motion", "viewer-1"},
        {ViewerSceneKind::Character, "character", "Vampire", "viewer-character",
            "resources/objects/vampire/dancing_vampire.dae", "50a726d817d34b4c83e056fad49d2f81"},
        {ViewerSceneKind::Shadow, "directional-shadow", "Directional shadows", "viewer-2"},
        {ViewerSceneKind::SpotShadow, "spot-shadow", "Spot shadows", "viewer-3"},
        {ViewerSceneKind::PointShadow, "point-shadow", "Point shadows", "viewer-4"},
        {ViewerSceneKind::Glass, "glass", "Glass transmission", "viewer-6"},
        {ViewerSceneKind::WeightedTransparency, "weighted-transparency", "Weighted transparency", "viewer-7"},
        {ViewerSceneKind::Default, "legacy", "Legacy viewer", "viewer-0"},
    }};
    return entries;
}

const ViewerSceneEntry& viewerScene(ViewerSceneKind kind) {
    const auto& entries = viewerScenes();
    const auto found = std::find_if(entries.begin(), entries.end(), [kind](const auto& entry) { return entry.kind == kind; });
    if (found == entries.end()) throw std::invalid_argument("Unknown Viewer scene kind.");
    return *found;
}

const ViewerSceneEntry* findViewerScene(std::string_view id) {
    const auto& entries = viewerScenes();
    const auto found = std::find_if(entries.begin(), entries.end(), [id](const auto& entry) { return entry.id == id; });
    return found == entries.end() ? nullptr : &*found;
}

void applyViewerSceneOptions(ViewerSceneKind kind, RenderFrameOptions& options) {
    if (kind == ViewerSceneKind::Showroom) {
        options.screenSpaceAo = {true, .62f, 2.25f, ScreenSpaceAoAlgorithm::Gtao};
        options.screenSpaceReflection.enabled = true;
        options.display.exposure = .82f;
        options.display.grade.enabled = true;
        options.display.grade.contrast = 1.22f;
    }
    if (isWindtide(kind)) {
        options.localLighting.mode = LocalLightingMode::Clustered;
        options.display.exposure = .98f;
        options.analyticFog.enabled = true;
        options.analyticFog.color = {.26f, .54f, .83f};
        options.analyticFog.extinction = .00028f;
        options.analyticFog.maxDistance = 425.f;
        auto& grade = options.display.grade;
        grade.enabled = true;
        grade.contrast = 1.14f;
        grade.shadows = {-.18f, -.025f, .14f};
        grade.midtones = {.03f, .025f, .01f};
        grade.highlights = {.04f, .01f, -.09f};
        options.screenSpaceAo.enabled = true;
        options.screenSpaceAo.radius = 1.35f;
        options.screenSpaceAo.strength = 2.15f;
    }
    if (kind == ViewerSceneKind::LightShaft || kind == ViewerSceneKind::Orrery) {
        options.froxelFog.localLighting.depthSamples = 6;
        if (options.froxelFog.tileSize == FroxelFogOptions{}.tileSize) {
            options.froxelFog.tileSize = 4;
            options.froxelFog.budgetTileLimit = 8;
        }
    }
    if (kind == ViewerSceneKind::Orrery) options.display.exposure = .92f;
    if ((kind == ViewerSceneKind::Temporal || isWindtide(kind)) &&
        options.upscaler == UpscalerMode::Spatial && options.sceneSamples == 1)
        options.upscaler = UpscalerMode::NativeTaa;
    if (kind == ViewerSceneKind::LocalFog || kind == ViewerSceneKind::LightShaft || kind == ViewerSceneKind::Orrery) {
        options.froxelFog.enabled = true;
        options.analyticFog.extinction = 0.f;
    }
}

Bounds frameViewerModel(Scene& scene, SceneNode& root, Camera& camera) {
    scene.updateWorldTransforms();
    const auto bounds = scene.visibleWorldBounds(root);
    if (!bounds.isValid()) return bounds;
    const float radius = glm::length(bounds.extents());
    if (!(radius > 0.f) || !std::isfinite(radius)) return bounds;
    // 预览相机按初始可见姿态的包围球构图，后续继续响应正常窗口输入。
    const float halfFov = glm::radians(.5f * camera.verticalFov());
    const auto distance = (std::max)(4.f * Camera::nearPlane, 1.15f * radius / std::sin(halfFov));
    if (!std::isfinite(distance) || distance + bounds.extents().z >= Camera::farPlane) {
        Logger::Info("Viewer retained its camera because the posed model does not fit the view depth range.");
        return bounds;
    }
    camera.setPosition(bounds.center() + glm::vec3(0.f, 0.f, distance));
    camera.setOrientation(-90.f, 0.f);
    return bounds;
}

Mesh* createViewerFloor(Scene& scene, AssetManager& assets) {
    MeshAsset floor;
    floor.name = "Viewer Floor";
    floor.hasNormals = true;
    floor.hasTexCoords = true;
    floor.hasTangents = true;
    floor.vertices = {
        {{-25.f, -.01f, -25.f}, {0, 1, 0}, {0, 25}, {1, 0, 0}, {0, 0, -1}},
        {{-25.f, -.01f,  25.f}, {0, 1, 0}, {0,  0}, {1, 0, 0}, {0, 0, -1}},
        {{ 25.f, -.01f,  25.f}, {0, 1, 0}, {25, 0}, {1, 0, 0}, {0, 0, -1}},
        {{ 25.f, -.01f, -25.f}, {0, 1, 0}, {25,25}, {1, 0, 0}, {0, 0, -1}},
    };
    floor.indices = {0, 1, 2, 0, 2, 3};
    floor.material = std::make_shared<MaterialAsset>();
    floor.material->name = floor.name;
    floor.material->material.name = floor.name;
    floor.material->material.roughness = .75f;
    floor.material->material.setDiffuseMap(assets.loadTexture2D("resources/textures/wood.png", true));
    auto* node = attachViewerMesh(scene, assets, floor, "viewer:default-floor", true);
    return node ? node->getMeshes().front().get() : nullptr;
}

bool addViewerBloomSample(Scene& scene, AssetManager& assets) {
    MeshAsset emitter;
    emitter.name = "Bloom Sample";
    emitter.hasNormals = true;
    emitter.vertices = {
        {{.38f, .30f, 0.f}, {0, 0, 1}, {}, {}, {}},
        {{.68f, .30f, 0.f}, {0, 0, 1}, {}, {}, {}},
        {{.68f, .64f, 0.f}, {0, 0, 1}, {}, {}, {}},
        {{.38f, .64f, 0.f}, {0, 0, 1}, {}, {}, {}},
    };
    emitter.indices = {0, 1, 2, 0, 2, 3};
    emitter.material = std::make_shared<MaterialAsset>();
    emitter.material->name = emitter.name;
    emitter.material->material.name = emitter.name;
    emitter.material->material.diffuseColor = glm::vec3(0.0f);
    emitter.material->material.emissiveColor = glm::vec3(8.0f, 3.0f, .5f);
    emitter.material->material.doubleSided = true;
    return attachViewerMesh(scene, assets, emitter, "viewer:bloom-sample", false) != nullptr;
}

namespace {
MeshAsset demoSurface(const char* name, float emission) {
    MeshAsset mesh;
    mesh.name = name;
    mesh.hasNormals = true;
    mesh.material = std::make_shared<MaterialAsset>();
    mesh.material->name = name;
    mesh.material->material.diffuseColor = glm::vec3(0);
    mesh.material->material.emissiveColor = glm::vec3(emission);
    mesh.material->material.doubleSided = true;
    return mesh;
}

void addDemoQuad(MeshAsset& mesh, float left, float bottom, float right, float top, float z, float lean = 0.f) {
    const auto i = static_cast<unsigned int>(mesh.vertices.size());
    for (auto position : {glm::vec3(left,bottom,z), glm::vec3(right,bottom,z),
        glm::vec3(right + lean,top,z), glm::vec3(left + lean,top,z)}) {
        MeshVertex vertex{};
        vertex.position = position;
        vertex.normal = {0, 0, 1};
        mesh.vertices.push_back(vertex);
    }
    mesh.indices.insert(mesh.indices.end(), {i, i+1, i+2, i, i+2, i+3});
}
}

namespace {
SceneNode* addViewerShadowGeometry(Scene& scene, AssetManager& assets, const glm::vec3& origin) {
    auto receiver = demoSurface("Shadow receiver", 0.f);
    auto caster = demoSurface("Offscreen caster", 0.f);
    receiver.material->material.diffuseColor = glm::vec3(.75f);
    caster.material->material.diffuseColor = glm::vec3(.2f, .3f, .45f);
    caster.material->material.doubleSided = false;
    addDemoQuad(receiver, -3.f, -3.f, 3.f, 3.f, 0.f);
    addDemoQuad(caster, -.45f, -.65f, .45f, .65f, 0.f);
    auto* receiverNode = attachViewerMesh(scene, assets, receiver, "viewer:shadow-receiver", false);
    auto* casterNode = attachViewerMesh(scene, assets, caster, "viewer:shadow-caster", true);
    if (!receiverNode || !casterNode) return nullptr;
    receiverNode->getTransform().setLocalPosition(origin);
    casterNode->getTransform().setLocalPosition(origin + glm::vec3(-2.4f, 0.f, 2.f));
    return casterNode;
}
} // 匿名命名空间结束

ViewerShadowDemo addViewerShadowDemo(Scene& scene, AssetManager& assets, const glm::vec3& origin, const ViewerShadowOptions& options) {
    auto* casterNode = addViewerShadowGeometry(scene, assets, origin);
    if (!casterNode) return {};
    // 光线在到达接收面前沿 +X 移动 2.4 个单位，阴影落在画面中央。
    auto& light = scene.addDirectionalLight({1.2f, 0.f, -1.f}, glm::vec3(1.f), 4.f);
    auto& shadow = light.getLight()->directionalShadow;
    shadow.maxDistance = 16.f;
    shadow.cascadeCount = options.cascadeCount;
    shadow.visualizeCascades = options.visualizeCascades;
    shadow.filter = options.filter;
    return {casterNode, &light, origin + glm::vec3(0.f, 0.f, 5.f)};
}

ViewerShadowDemo addViewerSpotShadowDemo(Scene& scene, AssetManager& assets, const glm::vec3& origin) {
    auto* casterNode = addViewerShadowGeometry(scene, assets, origin);
    if (!casterNode) return {};
    const glm::vec3 lightOffset(-4.8f, 0.f, 4.f);
    auto& light = scene.addSpotLight(origin + lightOffset, -lightOffset, glm::vec3(1.f), 8.f);
    auto& spot = *light.getLight();
    spot.innerAngle = 12.f;
    spot.outerAngle = 23.f;
    spot.range = 12.f;
    return {casterNode, &light, origin + glm::vec3(0.f, 0.f, 5.f)};
}

ViewerShadowDemo addViewerPointShadowDemo(Scene& scene, AssetManager& assets, const glm::vec3& origin) {
    auto* casterNode = addViewerShadowGeometry(scene, assets, origin);
    if (!casterNode) return {};
    const glm::vec3 lightOffset(-4.8f, 0.f, 4.f);
    auto& light = scene.addPointLight(origin + lightOffset, glm::vec3(1.f), 8.f);
    light.getLight()->range = 12.f;
    light.getLight()->castShadows = true;
    return {casterNode, &light, origin + glm::vec3(0.f, 0.f, 5.f)};
}

namespace {
MeshAsset viewerSphere() {
    constexpr unsigned rings = 32, sectors = 48;
    constexpr float radius = .49f;
    MeshAsset sphere;
    sphere.hasNormals = sphere.hasTexCoords = sphere.hasTangents = true;
    sphere.vertices.reserve((rings + 1) * (sectors + 1));
    for (unsigned ring = 0; ring <= rings; ++ring) {
        const float v = float(ring) / rings;
        const float polar = v * glm::pi<float>();
        const float ringRadius = std::sin(polar), height = std::cos(polar);
        for (unsigned sector = 0; sector <= sectors; ++sector) {
            const float u = float(sector) / sectors;
            const float angle = u * glm::two_pi<float>();
            const float azimuthX = std::sin(angle), azimuthZ = std::cos(angle);
            const glm::vec3 normal(ringRadius * azimuthX, height, ringRadius * azimuthZ);
            const glm::vec3 tangent(azimuthZ, 0.f, -azimuthX);
            sphere.vertices.push_back({radius * normal, normal, {u, 1.f - v}, tangent, glm::cross(normal, tangent)});
        }
    }
    for (unsigned ring = 0; ring < rings; ++ring) {
        for (unsigned sector = 0; sector < sectors; ++sector) {
            const unsigned a = ring * (sectors + 1) + sector;
            const unsigned b = a + sectors + 1;
            // 两极每个扇区只需一个有效三角形，绕序朝球外。
            if (ring) sphere.indices.insert(sphere.indices.end(), {a, b, a + 1});
            if (ring + 1 < rings) sphere.indices.insert(sphere.indices.end(), {a + 1, b, b + 1});
        }
    }

    return sphere;
}
}

ViewerPbrGrid addViewerPbrGrid(Scene& scene, AssetManager& assets) {
    auto sphere = viewerSphere();
    constexpr std::array<int, ViewerPbrGrid::columnCount> roughnessPercent{8, 26, 44, 66, 91};
    ViewerPbrGrid grid;
    for (std::size_t row = 0; row < grid.spheres.size(); ++row) {
        for (std::size_t column = 0; column < roughnessPercent.size(); ++column) {
            const auto percent = roughnessPercent[column];
            sphere.name = std::string(row == 0 ? "Dielectric" : "Metal") + " | Roughness " + std::to_string(percent) + "%";
            sphere.material = std::make_shared<MaterialAsset>();
            sphere.material->name = sphere.name;
            auto& material = sphere.material->material;
            material.workflow = MaterialWorkflow::MetallicRoughness;
            material.diffuseColor = {.72f, .29f, .12f};
            material.metallic = static_cast<float>(row);
            material.roughness = percent / 100.f;
            auto* node = attachViewerMesh(scene, assets, sphere, "viewer:pbr-sphere", false);
            if (!node) return {};
            const float x = (static_cast<float>(column) - (roughnessPercent.size() - 1) * .5f) * 1.13f;
            node->getTransform().setLocalPosition({x, row == 0 ? .62f : -.62f, 0.f});
            grid.spheres[row][column] = node;
        }
    }
    scene.setEnvironmentHdrPath("resources/textures/hdr/newport_loft.hdr");
    return grid;
}

bool addViewerLocalFog(Scene& scene) {
    const auto add = [&](const char* name, glm::vec3 position, glm::vec3 scale, const FogMedium& medium) {
        auto node = std::make_unique<SceneNode>(name);
        node->getTransform().setLocalPosition(position);
        node->getTransform().setLocalScale(scale);
        node->setFogMedium(medium);
        return scene.attach(std::move(node));
    };
    return add("Box fog", {-.95f, -.30f, .62f}, {1.25f, .8f, .63f}, {
            FogMediumShape::Box, .52f, {.72f, .81f, .88f}, .85f, 2.6f, FogDensityProfile{.72f, {.04f, 0.f, .02f}, .24f}}) &&
        add("Sphere fog", {.55f, .12f, .75f}, {1.45f, .95f, .75f}, {
            FogMediumShape::Sphere, .9f, {.9f, .82f, .71f}, .8f, 2.f, FogDensityProfile{.68f, {-.03f, .05f, 0.f}, .32f}});
}

bool addViewerLightShaft(Scene& scene, AssetManager& assets) {
    auto lamp = std::make_unique<SceneNode>("Spot Light");
    lamp->getTransform().setLocalPosition({-2.45f, 4.85f, .45f});
    SceneLight spot;
    spot.type = LightType::Spot;
    spot.direction = glm::normalize(glm::vec3(3.9f, -4.85f, -1.15f));
    spot.color = {1.f, .77f, .48f};
    spot.intensity = 34.f;
    spot.range = 10.f;
    spot.innerAngle = 6.f;
    spot.outerAngle = 17.f;
    spot.castShadows = true;
    lamp->setLight(spot);
    if (!scene.attach(std::move(lamp))) return false;

    // 雾箱覆盖舞台，环境源项为零。锥内亮度只来自投影聚光灯的单次散射。
    auto mist = std::make_unique<SceneNode>("Box fog");
    mist->getTransform().setLocalPosition({0.f, 2.f, -.5f});
    mist->getTransform().setLocalScale({5.f, 4.f, 3.4f});
    mist->setFogMedium(FogMedium{FogMediumShape::Box, .22f, {.87f, .93f, 1.f}, .55f, 7.f,
        FogDensityProfile{.35f, {.018f, .023f, 0.f}, 0.f}});
    if (!scene.attach(std::move(mist))) return false;

    auto stage = demoSurface("Stage floor", 0.f);
    stage.material->material.diffuseColor = {.08f, .12f, .18f};
    addDemoQuad(stage, -60.f, -5.f, 60.f, 48.f, 0.f);
    auto* floor = attachViewerMesh(scene, assets, stage, "viewer:stage", false);
    if (!floor) return false;
    floor->getTransform().setLocalRotation({-90.f, 0.f, 0.f});

    // 上方球体截断部分光路，余下的光束落到地面和下方球体。
    const auto orb = [&](const char* name, glm::vec3 position, float scale, glm::vec3 color) {
        auto sphere = viewerSphere();
        sphere.name = name;
        sphere.material = std::make_shared<MaterialAsset>();
        sphere.material->name = name;
        auto& surface = sphere.material->material;
        surface.workflow = MaterialWorkflow::MetallicRoughness;
        surface.diffuseColor = color;
        surface.roughness = .42f;
        auto* node = attachViewerMesh(scene, assets, sphere, "viewer:pbr-sphere", true);
        if (!node) return false;
        node->getTransform().setLocalPosition(position);
        node->getTransform().setLocalScale(glm::vec3(scale));
        return true;
    };
    return orb("Shaft occluder", {-.86f, 2.4f, -.18f}, .62f, {.18f, .3f, .42f}) &&
        orb("Ceramic sphere", {1.66f, .686f, -.7f}, 1.4f, {.85f, .68f, .45f});
}

bool addViewerGlassDemo(Scene& scene, AssetManager& assets) {
    const glm::vec3 stripeColors[]{glm::vec3(.16f, .48f, 1.35f), glm::vec3(1.4f, .85f, .24f)};
    for (int color = 0; color < 2; ++color) {
        const auto name = color == 0 ? "Blue stripes" : "Amber stripes";
        auto stripes = demoSurface(name, 0.f);
        stripes.material->material.emissiveColor = stripeColors[color];
        for (int stripe = color; stripe < 16; stripe += 2) {
            const float x = -3.2f + stripe * .4f;
            addDemoQuad(stripes, x, -2.1f, x + .4f, 2.1f, -1.4f);
        }
        if (!attachViewerMesh(scene, assets, stripes, color == 0 ? "viewer:blue-stripes" : "viewer:amber-stripes", false)) return false;
    }
    const auto addPane = [&](const char* name, const char* key, glm::vec3 position, float yaw, glm::vec3 absorption) {
        auto pane = demoSurface(name, .025f);
        auto& material = pane.material->material;
        material.workflow = MaterialWorkflow::MetallicRoughness;
        material.opacity = .82f;
        material.transmission = 1.f;
        material.refractiveIndex = 1.52f;
        material.transmissionThickness = .72f;
        material.transmissionAbsorption = absorption;
        addDemoQuad(pane, -1.25f, -.88f, 1.25f, .88f, 0.f);
        auto* node = attachViewerMesh(scene, assets, pane, key, false);
        if (!node) return false;
        node->getTransform().setLocalPosition(position);
        node->getTransform().setLocalRotation({0.f, yaw, 0.f});
        return true;
    };
    // 两块玻璃沿相反方向倾斜并穿过彼此，条纹用于观察折射位移。
    if (!addPane("Near teal glass", "viewer:near-glass", {-.34f, 0.f, .1f}, 28.f, {.85f, .12f, .06f}) ||
        !addPane("Far amber glass", "viewer:far-glass", {.34f, 0.f, -.15f}, -28.f, {.07f, .35f, .85f})) return false;
    scene.addPointLight({-.4f, 1.1f, 2.8f}, glm::vec3(1.f), 5.f);
    return true;
}

bool addViewerWeightedTransparencyDemo(Scene& scene, AssetManager& assets) {
    auto backdrop = demoSurface("Backdrop", .15f);
    addDemoQuad(backdrop, -3.f, -2.f, 3.f, 2.f, -1.5f);
    if (!attachViewerMesh(scene, assets, backdrop, "viewer:weighted-backdrop", false)) return false;
    const glm::vec3 colors[]{glm::vec3(2.8f, .45f, .13f), glm::vec3(.16f, .68f, 2.4f)};
    for (unsigned layer = 0; layer < viewerWeightedLayerCount; ++layer) {
        const auto name = "Weighted particle " + std::to_string(layer + 1);
        auto particle = demoSurface(name.c_str(), 0.f);
        auto& material = particle.material->material;
        material.emissiveColor = colors[layer % 2];
        material.opacity = .18f;
        material.weightedTransparency = true;
        addDemoQuad(particle, -.61f, -.61f, .61f, .61f, 0.f);
        if (auto* node = attachViewerMesh(scene, assets, particle, "viewer:weighted-particle", false)) {
            const float angle = glm::two_pi<float>() * layer / viewerWeightedLayerCount;
            node->getTransform().setLocalPosition({.54f * std::cos(angle), .54f * std::sin(angle), -.5f + .08f * layer});
            node->getTransform().setLocalRotation({0.f, 0.f, angle * 180.f / glm::pi<float>()});
        } else return false;
    }
    scene.addPointLight({-.4f, 1.1f, 2.8f}, glm::vec3(1.f), 5.f);
    return true;
}

bool ViewerTemporalDemo::initialize(Scene& scene, AssetManager& assets) {
    auto board = demoSurface("Checker backing", .125f);
    auto squares = demoSurface("Checker light squares", .75f);
    auto wires = demoSurface("Static fine lines", 2.f);
    auto moving = demoSurface("Moving wire panel", 3.f);
    addDemoQuad(board, -2.f, -1.f, 2.f, 1.f, -.002f);
    for (int y = 0; y < 4; ++y) for (int x = 0; x < 16; ++x) {
        if ((x + y) % 2 == 0) addDemoQuad(squares, -2.f + x * .25f, -1.f + y * .25f,
            -1.75f + x * .25f, -.75f + y * .25f, 0.f);
    }
    for (int i = 0; i < 30; ++i) {
        const float left = -1.8f + i * .12f;
        addDemoQuad(wires, left, .12f, left + .018f, .92f, 0.f, .11f);
    }
    // 宽边持续遮挡并露出棋盘，细杆提供可跟踪的运动采样点。
    addDemoQuad(moving, -.36f, -.72f, -.13f, -.08f, .4f);
    for (int i = 0; i < 6; ++i) {
        const float left = -.10f + i * .075f;
        addDemoQuad(moving, left, -.72f, left + .025f, -.08f, .4f);
    }
    if (!attachViewerMesh(scene, assets, board, "demo:taa-backing", false) ||
        !attachViewerMesh(scene, assets, squares, "demo:taa-squares", false) ||
        !attachViewerMesh(scene, assets, wires, "demo:taa-wires", false)) return false;
    auto* node = attachViewerMesh(scene, assets, moving, "demo:taa-moving", false);
    if (!node) return false;
    movingNode_ = node->getId();
    setTick(scene, 0);
    return true;
}

float ViewerTemporalDemo::movingX(unsigned tick) {
    const unsigned phase = tick % 240;
    return -.75f + .0125f * static_cast<float>(phase <= 120 ? phase : 240 - phase);
}

std::string ViewerTemporalDemo::playbackLabel() const {
    return paused_ ? "TAA demo paused | tick " + std::to_string(tick_) : "TAA demo playing";
}

void ViewerTemporalDemo::setTick(Scene& scene, unsigned tick) {
    tick_ = tick % 240;
    if (auto* node = scene.findNode(movingNode_)) node->getTransform().setLocalPosition({movingX(tick_), 0, 0});
}

bool ViewerTemporalDemo::update(Scene& scene, bool toggle, bool step, bool rewind) {
    if (toggle) paused_ = !paused_;
    if (rewind) setTick(scene, 0);
    else if (started_ && !toggle && (!paused_ || step)) setTick(scene, tick_ + 1);
    started_ = true;
    return toggle || rewind || (paused_ && step);
}

ViewerLightEmitter addViewerPointLight(Scene& scene, AssetManager& assets, const char* name,
    const glm::vec3& position, const glm::vec3& lightColor, float intensity, float range,
    const glm::vec3& emissiveColor) {
    MeshAsset emitter;
    emitter.name = name;
    emitter.hasNormals = true;
    struct CubeFace {
        glm::vec3 normal;
        glm::vec3 right;
    };
    const CubeFace faces[] = {
        {{1, 0, 0}, {0, 0, -1}}, {{-1, 0, 0}, {0, 0, 1}},
        {{0, 1, 0}, {1, 0, 0}}, {{0, -1, 0}, {1, 0, 0}},
        {{0, 0, 1}, {1, 0, 0}}, {{0, 0, -1}, {-1, 0, 0}}
    };
    const glm::vec2 corners[] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    constexpr float halfSize = 0.10f;
    for (const auto& face : faces) {
        const auto up = glm::cross(face.normal, face.right);
        const auto firstVertex = static_cast<unsigned int>(emitter.vertices.size());
        for (const auto& corner : corners) {
            const auto vertex = halfSize * (face.normal + corner.x * face.right + corner.y * up);
            emitter.vertices.push_back({vertex, face.normal, {}, {}, {}});
        }
        emitter.indices.insert(emitter.indices.end(),
            {firstVertex, firstVertex + 1, firstVertex + 2, firstVertex, firstVertex + 2, firstVertex + 3});
    }
    emitter.material = std::make_shared<MaterialAsset>();
    emitter.material->name = name;
    emitter.material->material.name = name;
    emitter.material->material.diffuseColor = glm::vec3(0.0f);
    emitter.material->material.emissiveColor = emissiveColor;

    auto* node = attachViewerMesh(scene, assets, emitter, "viewer:point-light-emitter", false);
    if (!node) return {};
    SceneLight light;
    light.color = lightColor;
    light.intensity = intensity;
    light.range = range;
    node->setLight(light);
    node->getTransform().setLocalPosition(position);
    return {node->getId()};
}

std::array<ViewerLightEmitter, 3> addViewerAccentLights(Scene& scene, AssetManager& assets) {
    // 查看器地面的中心区域留给导入的模型。
    // 默认曝光会压缩发光体高亮中心的亮度，较暗的光晕仍保留原有色相。
    return {
        addViewerPointLight(scene, assets, "Amber Point Light",
            {-12.f, .27f, -9.f}, {1.f, .5f, .08f}, .8f, 2.6f, {7.8f, 3.6f, 1.2f}),
        addViewerPointLight(scene, assets, "Cyan Point Light",
            {0.f, .35f, -17.f}, {.03f, .78f, 1.f}, .7f, 2.8f, {1.2f, 5.8f, 7.8f}),
        addViewerPointLight(scene, assets, "Magenta Point Light",
            {13.f, .24f, -10.f}, {1.f, .14f, .72f}, .8f, 2.5f, {7.5f, 1.2f, 5.2f}),
    };
}

}
