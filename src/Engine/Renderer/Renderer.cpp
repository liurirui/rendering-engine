#include "Renderer.h"

#include "Display/DisplayRenderer.h"
#include "MeshRenderer.h"
#include "PostProcessRenderer.h"
#include "RenderGraph/RenderGraph.h"
#include <Assets/AssetManager.h>
#include <Base/Logger.h>

NAMESPACE_START

Renderer::Renderer(RenderContext& renderContext, AssetManager& assetManager)
    : renderContext_(renderContext), assetManager_(assetManager), renderTargetPool_(renderContext), frameGraph_(&renderTargetPool_) {
    meshRenderer_.reset(new MeshRenderer(renderContext_, assetManager_));
    postProcessRenderer_.reset(new PostProcessRenderer(renderContext_, assetManager_));
    displayRenderer_.reset(new DisplayRenderer(renderContext_, assetManager_.getShaderLibrary()));
}

Renderer::~Renderer() = default;

RenderedFrame Renderer::renderFrame(const RenderFrameInput& input, const Camera& camera, const RenderFrameOptions& options) {
    return renderFrame(input, camera, options, false);
}

RenderedFrame Renderer::renderFrame(const RenderFrameInput& input, const Camera& camera,
    const RenderFrameOptions& options, bool sceneInput) {
    // 每帧由 Renderer 组织完整流程；Example 不再直接拼接 shadow、scene 和 post pass。
    // 500ms 节流检查外置 Shader 文件；成功时原子替换 program，失败保留上一版。
    assetManager_.getShaderLibrary().updateHotReload();
    frameGraph_.clear();
    if (!meshRenderer_->hasValidTarget()) {
        postProcessRenderer_->invalidateMotionHistory();
        return {};
    }

    auto& sceneTarget = meshRenderer_->getTargetFrameBuffer();
    const auto* sceneColor = sceneTarget.colorAttachments.front().texture;
    RenderedFrame frame;
    frame.view = camera.getView(static_cast<float>(sceneColor->width()) / sceneColor->height());
    if (input.historyKey == 0 || previousHistoryKey_ != input.historyKey || previousSceneInput_ != sceneInput ||
        previousCameraId_ != frame.view.cameraId || !(previousViewId_ == options.viewId) || options.resetMotionHistory) {
        postProcessRenderer_->invalidateMotionHistory();
    }
    previousHistoryKey_ = input.historyKey;
    previousSceneInput_ = sceneInput;
    previousCameraId_ = frame.view.cameraId;
    previousViewId_ = options.viewId;

    const auto subpixel = [](float offset) {
        return std::isfinite(offset) ? std::clamp(offset, -.5f, .5f) : 0.f;
    };
    frame.jitterPixels = {subpixel(options.jitterPixels.x), subpixel(options.jitterPixels.y)};
    CameraView rasterView = frame.view;
    if (frame.jitterPixels != glm::vec2(0.f)) {
        glm::mat4 shift(1.f);
        shift[3].x = 2.f * frame.jitterPixels.x / sceneColor->width();
        shift[3].y = 2.f * frame.jitterPixels.y / sceneColor->height();
        rasterView.projection = shift * frame.view.projection;
    }
    const auto sceneOutput = meshRenderer_->render(input, rasterView, frameGraph_, options);
    const auto hdrOutputs = postProcessRenderer_->render(frameGraph_, sceneTarget, sceneOutput.hdr, options);
    const auto displayOutputs = displayRenderer_->render(frameGraph_, hdrOutputs,
        sceneColor->width(), sceneColor->height(), options.display);

    const bool graphValid = frameGraph_.execute(&renderContext_);
    lastRenderGraphStats_ = frameGraph_.stats();
    if (!graphValid) return {};

    if (!frameGraph_.wasWritten(sceneOutput.hdr)) {
        meshRenderer_->handleUnwrittenScene(frameGraph_, sceneOutput);
        return {};
    }
    frame.color = resolveFrameColor(frameGraph_, hdrOutputs);
    frame.displayColor = resolveFrameColor(frameGraph_, displayOutputs);
    frame.sceneSamples = meshRenderer_->sceneSamples();
    frame.sceneSampleFallback = meshRenderer_->sceneSampleFallback();
    frame.sceneAttachmentBytes = meshRenderer_->sceneAttachmentBytes();
    return frame;
}

void Renderer::resize(int width, int height) {
    // 窗口尺寸变化由这里统一分发，确保投影矩阵和所有 RenderTarget 同步更新。
    if (width <= 0 || height <= 0) {
        return;
    }
    const bool sizeChanged = renderContext_.windowsWidth != width || renderContext_.windowsHeight != height;
    if (!sizeChanged && meshRenderer_->hasValidTarget()) return;

    frameGraph_.clear();
    if (!meshRenderer_->resize(width, height)) {
        Logger::Error("Renderer resize failed. Keeping the previous scene target.");
        return;
    }
    if (sizeChanged) {
        postProcessRenderer_->releaseMotionTargets();
        renderTargetPool_.clear();
    }
    renderContext_.windowsWidth = width;
    renderContext_.windowsHeight = height;
    const std::string status = sizeChanged ? "Renderer resized." : "Renderer scene target recovered.";
    Logger::Info(status + " width=" + std::to_string(width) + ", height=" + std::to_string(height));
}

const RenderStats& Renderer::getRenderStats() const {
    return meshRenderer_->getRenderStats();
}

NAMESPACE_END
