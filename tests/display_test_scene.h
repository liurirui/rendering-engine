#pragma once

#include <Engine/Assets/AssetManager.h>
#include "mesh_upload_fixture.h"
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Renderer/RenderFrameInput.h>

namespace display_tests {

inline realtimerenderingengine::RenderFrameInput createEdgeScene(realtimerenderingengine::AssetManager& assets) {
    using namespace realtimerenderingengine;
    MeshAsset mesh;
    mesh.name = "Triangle and thin rod";
    mesh.hasNormals = true;
    const glm::vec2 positions[] = {
        {-.90f, -.78f}, {.10f, -.75f}, {-.82f, .78f},
        {.42f, -.74f}, {.468f, -.75f}, {.70f, .69f}, {.651f, .70f}
    };
    for (const auto& position : positions) {
        MeshVertex vertex{};
        vertex.position = glm::vec3(position, 0.0f);
        vertex.normal = glm::vec3(0.0f, 0.0f, 1.0f);
        mesh.vertices.push_back(vertex);
        mesh.localBounds.encapsulate(vertex.position);
    }
    mesh.indices = {0, 1, 2, 3, 4, 5, 3, 5, 6};
    auto material = std::make_shared<MaterialAsset>();
    material->material.diffuseColor = glm::vec3(0.0f);
    material->material.emissiveColor = glm::vec3(3.0f);
    RenderInstance instance;
    instance.meshResource = mesh_test::upload(assets, "tests:display-edges", mesh);
    instance.materialAsset = material;
    instance.localBounds = mesh.localBounds;
    instance.castShadows = false;
    RenderFrameInput input;
    input.instances.push_back(instance);
    return input;
}

} // 命名空间 display_tests 结束
