#pragma once

#include <Base/Constants.h>
#include <Base/Camera.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <Renderer/RenderTargetPool.h>
#include <Renderer/RenderFrameInput.h>
#include <Renderer/RenderFrameOptions.h>
#include <cstdint>
#include <memory>

NAMESPACE_START

class AssetManager;
class DisplayRenderer;
class MeshRenderer;
class PostProcessRenderer;
class RenderContext;
class Scene;
class Texture2D;
struct RenderStats;

struct RenderedFrame {
    // Borrowed linear HDR color, valid until the next render, resize, or destruction.
    const Texture2D* color = nullptr;
    // The camera snapshot used to render color. Meaningful only when color is present.
    CameraView view;
    // Borrowed tone-mapped linear color, valid for the same interval as color.
    const Texture2D* displayColor = nullptr;
    // Actual scene samples before resolve. The exported textures are single-sampled.
    std::uint32_t sceneSamples = 1;
    // Estimated storage for persistent scene color, Bloom mask and depth attachments.
    std::size_t sceneAttachmentBytes = 0;
    // Why the requested tier was unavailable. Meaningful only on a published color frame.
    SceneSampleFallback sceneSampleFallback = SceneSampleFallback::None;
    // Applied raster displacement. The published view remains stable for picking.
    glm::vec2 jitterPixels{0.f};
};

class Renderer {
public:
    Renderer(RenderContext& renderContext, AssetManager& assetManager);
    ~Renderer();

    // Borrowed linear HDR color, valid until the next render, resize, or destruction.
    const Texture2D* render(Scene& scene, Camera& camera, const RenderFrameOptions& options = {});
    RenderedFrame renderFrame(Scene& scene, const Camera& camera, const RenderFrameOptions& options = {});
    RenderedFrame renderFrame(const RenderFrameInput& input, const Camera& camera, const RenderFrameOptions& options = {});
    // Retry unavailable targets even at the current extent. An already valid extent is a no-op.
    void resize(int width, int height);

    const RenderStats& getRenderStats() const;
    const RenderGraph::Stats& getLastRenderGraphStats() const { return lastRenderGraphStats_; }
    const RenderTargetPool::Stats& getRenderTargetPoolStats() const { return renderTargetPool_.stats(); }

private:
    RenderedFrame renderFrame(const RenderFrameInput& input, const Camera& camera,
        const RenderFrameOptions& options, bool sceneInput);
    RenderContext& renderContext_;
    AssetManager& assetManager_;
    std::unique_ptr<MeshRenderer> meshRenderer_;
    std::unique_ptr<PostProcessRenderer> postProcessRenderer_;
    std::unique_ptr<DisplayRenderer> displayRenderer_;
    // Renderer 是跨帧 transient GPU 资源缓存的唯一所有者；每帧 RenderGraph 只借用它。
    RenderTargetPool renderTargetPool_;
    RenderGraph frameGraph_;
    RenderGraph::Stats lastRenderGraphStats_;
    std::uint64_t previousHistoryKey_ = 0;
    bool previousSceneInput_ = false;
    std::uint64_t previousCameraId_ = 0;
    RenderViewId previousViewId_;
};

NAMESPACE_END
