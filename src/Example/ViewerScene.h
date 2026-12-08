#pragma once

namespace realtimerenderingengine {

class AssetManager;
class Mesh;
class Scene;

// Returned mesh is owned by the scene.
Mesh* createViewerFloor(Scene& scene, AssetManager& assets);

}
