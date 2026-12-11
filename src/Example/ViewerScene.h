#pragma once

#include <Engine/Base/Light.h>
#include <array>
#include <cstdint>
#include <string>
#include <glm/vec3.hpp>

namespace realtimerenderingengine {

class AssetManager;
class DirectionLight;
class Mesh;
class PointLight;
class Scene;
class SceneNode;

enum class ViewerSceneKind { Default, Temporal, Shadow, SpotShadow, PointShadow };

// 返回的网格由场景持有。
Mesh* createViewerFloor(Scene& scene, AssetManager& assets);
bool addViewerBloomSample(Scene& scene, AssetManager& assets);

struct ViewerShadowDemo {
    SceneNode* caster = nullptr;
    DirectionLight* light = nullptr;
    glm::vec3 cameraPosition{};
};
struct ViewerShadowOptions {
    unsigned int cascadeCount = 1;
    bool visualizeCascades = false;
    DirectionalShadowFilter filter = DirectionalShadowFilter::PCF3x3;
};
inline const glm::vec3 viewerShadowDemoOrigin(900.f, 50.f, -700.f);
// 几何和相机使用同一世界偏移，便于用近原点场景作对照。
ViewerShadowDemo addViewerShadowDemo(Scene& scene, AssetManager& assets,
    const glm::vec3& origin = viewerShadowDemoOrigin, const ViewerShadowOptions& options = {});

struct ViewerSpotShadowDemo {
    SceneNode* caster = nullptr;
    SpotLight* light = nullptr;
    glm::vec3 cameraPosition{};
};
ViewerSpotShadowDemo addViewerSpotShadowDemo(Scene& scene, AssetManager& assets,
    const glm::vec3& origin = viewerShadowDemoOrigin);

struct ViewerPointShadowDemo {
    SceneNode* caster = nullptr;
    PointLight* light = nullptr;
    glm::vec3 cameraPosition{};
};
ViewerPointShadowDemo addViewerPointShadowDemo(Scene& scene, AssetManager& assets,
    const glm::vec3& origin = viewerShadowDemoOrigin);

class ViewerTemporalDemo {
public:
    bool initialize(Scene& scene, AssetManager& assets);
    // 推进一帧，并报告本次回放操作是否中断时间连续性。
    bool update(Scene& scene, bool toggle, bool step, bool rewind);
    void setTick(Scene& scene, unsigned tick);
    unsigned tick() const { return tick_; }
    std::string playbackLabel() const;
    static float movingX(unsigned tick);
private:
    std::uint64_t movingNode_ = 0;
    unsigned tick_ = 0;
    bool started_ = false, paused_ = false;
};

struct ViewerLightEmitter {
    PointLight* light = nullptr; // 从场景借用。
    std::uint64_t nodeId = 0;

    bool hasEmitter() const { return nodeId != 0; }
    void syncLightPosition(const Scene& scene) const;
};

ViewerLightEmitter addViewerPointLight(Scene& scene, AssetManager& assets, const char* name,
    const glm::vec3& position, const glm::vec3& lightColor, float intensity, float range,
    const glm::vec3& emissiveColor);
std::array<ViewerLightEmitter, 3> addViewerAccentLights(Scene& scene, AssetManager& assets);

}
