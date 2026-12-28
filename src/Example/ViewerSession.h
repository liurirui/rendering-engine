#pragma once

#include "FlyCameraController.h"
#include <Renderer/RenderFrameOptions.h>
#include "ViewerModelImport.h"
#include "ViewerTemporalInput.h"
#include <Application/MaterialTextures.h>

namespace realtimerenderingengine {

struct RenderFrameOptions;
struct RenderedFrame;
class Renderer;
class GraphProfiler;

// 保留两个旧 Viewer 的默认内容和七帧 Vulkan 冒烟夹具。
enum class ViewerLegacyScene { OpenGL, Vulkan, VulkanSmoke };

struct ViewerFrameInput {
    glm::vec3 cameraMotion{0.f};
    ViewerTemporalKeys temporalKeys;
    bool acceptTemporalKeys = false;
};

// 会话借用设备线程上的 AssetManager。窗口、UI 后端和呈现仍由宿主管理。
class ViewerSession {
public:
    static const char* projectPreset(ViewerSceneKind kind, ViewerLegacyScene layout);
    ViewerSession(AssetManager& assets, ViewerSceneKind kind, ViewerLegacyScene legacyScene,
        const ViewerShadowOptions& shadowOptions, const ViewerImportOptions& importOptions, bool restoreProject = false);
    ~ViewerSession();
    ViewerSession(const ViewerSession&) = delete;
    ViewerSession& operator=(const ViewerSession&) = delete;

    Scene& scene() { return scene_; }
    Camera& camera() { return camera_; }
    FlyCameraController& flyCamera() { return flyCamera_; }
    ProjectDocument& document() { return document_; }
    ViewerModelImport& modelImport() { return modelImport_; }
    MaterialTextures& textures() { return textures_; }
    const std::optional<MaterialTarget>& floorTarget() const { return floorTarget_; }
    SceneNode::Id initialSelection() const { return initialSelection_; }
    SceneNode::Id showcaseSubject() const { return showcaseSubject_; }
    const ViewerSceneEntry& sceneEntry() const { return viewerScene(kind_); }
    SceneNode* directionalShadowCaster() const { return directionalShadowCaster_; }
    bool isTemporalDemo() const { return kind_ == ViewerSceneKind::Temporal; }
    std::string sceneLabel() const;
    glm::vec4 clearColor() const;

    RenderedFrame renderFrame(Renderer& renderer, const RenderFrameOptions& options, GraphProfiler* profiler = nullptr);
    void pollImports(RenderFrameOptions& options);
    // 宿主对每个进入模拟的帧传一次单调秒值。不可绘制时挂起，恢复的首帧间隔为零。
    void advanceFrame(double monotonicSeconds, const ViewerFrameInput& input, RenderFrameOptions& options);
    // 固定回放以每秒 60 tick 计算场景秒，角色与运动夹具使用同一个采样时刻。
    void sampleTick(unsigned tick, RenderFrameOptions& options);
    // 只对待发布的候选会话调用。预设模型由文件中的实例记录恢复。
    bool loadProject(const std::filesystem::path& path);
    bool hasPendingProjectWork() const { return modelImport_.busy() || textures_.busy(); }
    void suspendFrame() { previousFrameTime_.reset(); }
    void close();

private:
    Scene& initializeScene(AssetManager& assets, ViewerLegacyScene legacyScene, const ViewerShadowOptions& shadowOptions);
    void initializeLegacyScene(AssetManager& assets, ViewerLegacyScene legacyScene);
    void prepareCharacter(bool play, bool newCharacter);

    ViewerSceneKind kind_;
    Scene scene_;
    Camera camera_;
    FlyCameraController flyCamera_{camera_};
    ViewerTemporalDemo temporalDemo_;
    ViewerTemporalInput temporalInput_;
    std::optional<MaterialTarget> floorTarget_;
    SceneNode* directionalShadowCaster_ = nullptr;
    SceneNode::Id initialSelection_ = 0;
    SceneNode::Id showcaseSubject_ = 0;
    SceneNode::Id character_ = 0;
    std::optional<double> previousFrameTime_;
    Weather weather_;
    bool surfaceWeatherEnabled_ = false;
    SurfaceWeather surfaceWeather_;
    double sceneSeconds_ = 0.;
    bool closed_ = false;
    // 构造文档时登记预设网格。此处的成员顺序保证预设先于文档建立。
    ProjectDocument document_;
    ViewerModelImport modelImport_;
    MaterialTextures textures_;
};

}
