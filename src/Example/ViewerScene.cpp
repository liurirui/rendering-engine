#include "ViewerScene.h"

#include <Engine/Base/AssetManager.h>
#include <Engine/Base/AssetTypes.h>
#include <Engine/Base/Scene.h>
#include <Engine/Renderer/MeshResource.h>

namespace realtimerenderingengine {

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
    for (const auto& vertex : floor.vertices) floor.localBounds.encapsulate(vertex.position);
    auto resource = assets.loadMeshResource("viewer:default-floor", floor);
    if (!resource) return nullptr;

    auto material = std::make_shared<MaterialAsset>();
    material->name = "Viewer Floor";
    material->material.name = material->name;
    material->material.roughness = .75f;
    material->material.setDiffuseMap(assets.loadTexture2D("resources/textures/wood.png", true));

    std::unique_ptr<GameObject> node(new GameObject(floor.name));
    std::unique_ptr<Mesh> mesh(new Mesh());
    mesh->name = floor.name;
    mesh->localBounds = floor.localBounds;
    mesh->hasNormals = floor.hasNormals;
    mesh->hasTexCoords = floor.hasTexCoords;
    mesh->hasTangents = floor.hasTangents;
    mesh->numVertex = static_cast<unsigned int>(floor.vertices.size());
    mesh->resource = resource;
    mesh->materialAsset = material;
    Mesh* result = mesh.get();
    node->addMesh(std::move(mesh));
    if (!scene.attach(node.get())) return nullptr;
    node.release();
    return result;
}

}
