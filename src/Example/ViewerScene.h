#pragma once

#include <Engine/Base/Light.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <glm/vec3.hpp>

namespace realtimerenderingengine {

class AssetManager;
struct Bounds;
class Camera;
class DirectionLight;
class Mesh;
struct MeshAsset;
class PointLight;
class Scene;
class SceneNode;
struct RenderFrameOptions;

enum class ViewerSceneKind {
    Default, Temporal, Shadow, SpotShadow, PointShadow, PbrGrid, Glass, WeightedTransparency, LocalFog, Character, LightShaft,
    Orrery, Windtide, WindtideLegacy
};

struct ViewerSceneEntry {
    ViewerSceneKind kind;
    const char* id;
    const char* label;
    const char* projectPreset;
    const char* modelPath = nullptr;
    const char* presetModelId = nullptr;
    // 新建时从模板恢复完整场景。用户另存的项目始终以自己的对象清单为准。
    const char* projectTemplate = nullptr;
};

const std::array<ViewerSceneEntry, 14>& viewerScenes();
const ViewerSceneEntry& viewerScene(ViewerSceneKind kind);
const ViewerSceneEntry* findViewerScene(std::string_view id);
void applyViewerSceneOptions(ViewerSceneKind kind, RenderFrameOptions& options);

// 自制几何与其他预设共用资产缓存。返回的节点由场景持有。
SceneNode* attachViewerMesh(Scene& scene, AssetManager& assets, const MeshAsset& mesh,
    const char* key, bool castShadows);
SceneNode* addViewerOrrery(Scene& scene, AssetManager& assets);
void addViewerIsland(Scene& scene, AssetManager& assets);
void addHarborEnvironment(Scene& scene, AssetManager& assets);

// 返回的网格由场景持有。
Mesh* createViewerFloor(Scene& scene, AssetManager& assets);
bool addViewerBloomSample(Scene& scene, AssetManager& assets);
Bounds frameViewerModel(Scene& scene, SceneNode& root, Camera& camera);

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

struct ViewerPbrGrid {
    static constexpr std::size_t columnCount = 5;
    // 从 Scene 借用节点。上排为非金属，下排为金属，各排从左到右增加粗糙度。
    std::array<std::array<SceneNode*, columnCount>, 2> spheres{};
    glm::vec3 cameraPosition{0.f, 0.f, 6.3f};
    explicit operator bool() const { return spheres.back().back() != nullptr; }
};

ViewerPbrGrid addViewerPbrGrid(Scene& scene, AssetManager& assets);
bool addViewerLocalFog(Scene& scene);
bool addViewerLightShaft(Scene& scene, AssetManager& assets);

inline const glm::vec3 viewerGlassCameraPosition(0.f, 0.f, 4.f);
bool addViewerGlassDemo(Scene& scene, AssetManager& assets);
inline constexpr unsigned viewerWeightedLayerCount = 12;
bool addViewerWeightedTransparencyDemo(Scene& scene, AssetManager& assets);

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
    std::uint64_t nodeId = 0;

    bool hasEmitter() const { return nodeId != 0; }
};

ViewerLightEmitter addViewerPointLight(Scene& scene, AssetManager& assets, const char* name,
    const glm::vec3& position, const glm::vec3& lightColor, float intensity, float range,
    const glm::vec3& emissiveColor);
std::array<ViewerLightEmitter, 3> addViewerAccentLights(Scene& scene, AssetManager& assets);

}
