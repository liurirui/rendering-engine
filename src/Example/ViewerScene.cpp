#include "ViewerScene.h"

#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Assets/MeshResource.h>

namespace realtimerenderingengine {
namespace {

SceneNode* attachViewerMesh(Scene& scene, AssetManager& assets, MeshAsset& asset,
    const char* key, bool castShadows) {
    for (const auto& vertex : asset.vertices) asset.localBounds.encapsulate(vertex.position);
    auto resource = assets.loadMeshResource(key, asset);
    if (!resource) return nullptr;

    auto node = std::make_unique<SceneNode>(asset.name);
    auto mesh = std::make_unique<Mesh>();
    mesh->name = asset.name;
    mesh->localBounds = asset.localBounds;
    mesh->hasNormals = asset.hasNormals;
    mesh->hasTexCoords = asset.hasTexCoords;
    mesh->hasTangents = asset.hasTangents;
    mesh->castShadows = castShadows;
    mesh->resource = std::move(resource);
    mesh->materialAsset = asset.material;
    auto* result = node.get();
    node->addMesh(std::move(mesh));
    return scene.attach(std::move(node)) ? result : nullptr;
}

} // namespace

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

ViewerLightEmitter addViewerPointLight(Scene& scene, AssetManager& assets, const char* name,
    const glm::vec3& position, const glm::vec3& lightColor, float intensity, float range,
    const glm::vec3& emissiveColor) {
    auto* light = static_cast<PointLight*>(scene.AddLight(LightType::Point, position, lightColor, intensity));
    light->setRange(range);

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
    if (!node) return {light, 0};
    node->getTransform().setLocalPosition(position);
    return {light, node->getId()};
}

std::array<ViewerLightEmitter, 3> addViewerAccentLights(Scene& scene, AssetManager& assets) {
    // Leave the center of the viewer floor clear for imported models.
    // The default exposure compresses the bright emitter cores. The weaker halo keeps its hue.
    return {
        addViewerPointLight(scene, assets, "Amber Point Light",
            {-12.f, .27f, -9.f}, {1.f, .5f, .08f}, .8f, 2.6f, {7.8f, 3.6f, 1.2f}),
        addViewerPointLight(scene, assets, "Cyan Point Light",
            {0.f, .35f, -17.f}, {.03f, .78f, 1.f}, .7f, 2.8f, {1.2f, 5.8f, 7.8f}),
        addViewerPointLight(scene, assets, "Magenta Point Light",
            {13.f, .24f, -10.f}, {1.f, .14f, .72f}, .8f, 2.5f, {7.5f, 1.2f, 5.2f}),
    };
}

void ViewerLightEmitter::syncLightPosition(const Scene& scene) const {
    const auto* node = scene.findNode(nodeId);
    if (!node || !light) return;

    // Editor transforms can change after the last render, so use the current local matrices.
    glm::vec4 position(0.0f, 0.0f, 0.0f, 1.0f);
    for (auto* ancestor = node; ancestor; ancestor = ancestor->getParent()) {
        position = ancestor->getTransform().getLocalMatrix() * position;
    }
    light->setPosition(glm::vec3(position));
}

}
