#pragma once

#include <array>
#include <cstdint>
#include <glm/vec3.hpp>

namespace realtimerenderingengine {

class AssetManager;
class Mesh;
class PointLight;
class Scene;

// Returned mesh is owned by the scene.
Mesh* createViewerFloor(Scene& scene, AssetManager& assets);
bool addViewerBloomSample(Scene& scene, AssetManager& assets);

struct ViewerLightEmitter {
    PointLight* light = nullptr; // Borrowed from the scene.
    std::uint64_t nodeId = 0;

    bool hasEmitter() const { return nodeId != 0; }
    void syncLightPosition(const Scene& scene) const;
};

ViewerLightEmitter addViewerPointLight(Scene& scene, AssetManager& assets, const char* name,
    const glm::vec3& position, const glm::vec3& lightColor, float intensity, float range,
    const glm::vec3& emissiveColor);
std::array<ViewerLightEmitter, 3> addViewerAccentLights(Scene& scene, AssetManager& assets);

}
