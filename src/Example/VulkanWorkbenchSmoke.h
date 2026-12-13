#pragma once

#include "ViewerSession.h"
#include "ViewerWindowPresentation.h"
#include <filesystem>

namespace realtimerenderingengine {

class VulkanRenderContext;
struct RenderedFrame;

// 实际 Viewer 的导航回放。用独立资产管理器生成文档，待测窗口必须冷加载覆盖贴图。
class VulkanWorkbenchSmoke {
public:
    VulkanWorkbenchSmoke(VulkanRenderContext& context, const AssetManager& viewerAssets, ViewerWorkbenchSmoke mode);
    ~VulkanWorkbenchSmoke();
    VulkanWorkbenchSmoke(const VulkanWorkbenchSmoke&) = delete;
    VulkanWorkbenchSmoke& operator=(const VulkanWorkbenchSmoke&) = delete;

    void checkCaptureAvailability();
    void afterEditorDraw(unsigned frame);
    void recordWindowPixels(unsigned frame);
    bool afterPresent(unsigned frame, bool cleared, bool uiDrawn, const RenderFrameOptions& options,
        const RenderedFrame& rendered, ViewerSession& session, const AssetManager& assets);
    bool captureUnavailable() const { return captureRequested() && !captureAvailable_; }

private:
    void verifyOpenedProject(ViewerSession& session, const AssetManager& assets) const;
    void verifyWindowPixels(unsigned frame, bool cleared) const;
    std::size_t greenPixels(const RenderedFrame& frame) const;
    bool captureRequested() const { return mode_ != ViewerWorkbenchSmoke::Controls; }

    VulkanRenderContext& context_;
    std::filesystem::path folder_, project_, image_;
    std::filesystem::path captureFolder_;
    ViewerWorkbenchSmoke mode_;
    bool captureAvailable_ = false;
    bool checkedCapture_ = false;
    glm::vec2 markerUv_{0.f};
    std::size_t originalGreenPixels_ = 0;
};

}
