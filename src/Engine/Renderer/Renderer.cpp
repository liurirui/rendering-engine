#include "Renderer.h"

#include "MeshRenderer.h"
#include "PostProcessRenderer.h"
#include "RenderGraph/RenderGraph.h"
#include <Base/AssetManager.h>
#include <Base/Camera.h>
#include <Base/Logger.h>
#include <Base/Scene.h>
#include <glad.h>

NAMESPACE_START

Renderer::Renderer(RenderContext& renderContext, AssetManager& assetManager)
    : renderContext_(renderContext), assetManager_(assetManager), renderTargetPool_(renderContext), frameGraph_(&renderTargetPool_) {
    meshRenderer_.reset(new MeshRenderer(renderContext_, assetManager_));
    postProcessRenderer_.reset(new PostProcessRenderer(renderContext_, assetManager_));
}

Renderer::~Renderer() = default;

const Texture2D* Renderer::render(Scene& scene, Camera& camera, const RenderFrameOptions& options) {
    // 每帧由 Renderer 组织完整流程；Example 不再直接拼接 shadow、scene 和 post pass。
    // 500ms 节流检查外置 Shader 文件；成功时原子替换 program，失败保留上一版。
    assetManager_.getShaderLibrary().updateHotReload();
    frameGraph_.clear();
    if (renderContext_.windowsWidth <= 0 || renderContext_.windowsHeight <= 0) {
        postProcessRenderer_->invalidateMotionHistory();
        return nullptr;
    }

    const auto cameraAddress = reinterpret_cast<std::uintptr_t>(&camera);
    if (previousSceneId_ != scene.getInstanceId() || previousCameraAddress_ != cameraAddress || options.resetMotionHistory) {
        postProcessRenderer_->invalidateMotionHistory();
    }
    previousSceneId_ = scene.getInstanceId();
    previousCameraAddress_ = cameraAddress;

    scene.updateWorldTransforms();
    meshRenderer_->setSceneClearColor(options.clearColor);
    meshRenderer_->render(scene, &camera, frameGraph_, options.debugLightMarkers);
    auto& sceneTarget = meshRenderer_->getTargetFrameBuffer();
    postProcessRenderer_->render(frameGraph_, sceneTarget, options);

    frameGraph_.execute(&renderContext_);
    lastRenderGraphStats_ = frameGraph_.stats();
    if (lastRenderGraphStats_.reorderedPassCount > 0) {
        Logger::Info("RenderGraph reordered passes. passCount=" + std::to_string(lastRenderGraphStats_.passCount) +
            ", edges=" + std::to_string(lastRenderGraphStats_.dependencyEdgeCount) +
            ", moved=" + std::to_string(lastRenderGraphStats_.reorderedPassCount));
    }

    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);

    const auto* postColor = postProcessRenderer_->frameColor();
    if (postColor) return postColor;
    return sceneTarget.colorAttachments.empty() ? nullptr : sceneTarget.colorAttachments.front().texture;
}

void Renderer::resize(int width, int height) {
    // 窗口尺寸变化由这里统一分发，确保投影矩阵和所有 RenderTarget 同步更新。
    if (width <= 0 || height <= 0) {
        return;
    }
    const bool sizeChanged = renderContext_.windowsWidth != width || renderContext_.windowsHeight != height;
    frameGraph_.clear();
    if (!sizeChanged) return;
    renderTargetPool_.clear();
    renderContext_.windowsWidth = width;
    renderContext_.windowsHeight = height;
    meshRenderer_->resize(width, height);
    postProcessRenderer_->resize(width, height);
    Logger::Info("Renderer resized. width=" + std::to_string(width) + ", height=" + std::to_string(height));
}

const RenderStats& Renderer::getRenderStats() const {
    return meshRenderer_->getRenderStats();
}

NAMESPACE_END
