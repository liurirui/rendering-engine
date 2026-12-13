#pragma once

#include "ViewerSession.h"
#include <filesystem>

namespace realtimerenderingengine {

class VulkanRenderContext;
struct RenderedFrame;

// 实际 Viewer 的导航回放。用独立资产管理器生成文档，待测窗口必须冷加载覆盖贴图。
class VulkanWorkbenchSmoke {
public:
    explicit VulkanWorkbenchSmoke(VulkanRenderContext& context, AssetManager& viewerAssets);
    ~VulkanWorkbenchSmoke();
    VulkanWorkbenchSmoke(const VulkanWorkbenchSmoke&) = delete;
    VulkanWorkbenchSmoke& operator=(const VulkanWorkbenchSmoke&) = delete;

    void afterEditorDraw(unsigned frame);
    bool afterPresent(unsigned frame, bool cleared, bool uiDrawn, const RenderFrameOptions& options,
        const RenderedFrame& rendered, ViewerSession& session);

private:
    void verifyOpenedProject(ViewerSession& session) const;
    std::size_t greenPixels(const RenderedFrame& frame) const;

    VulkanRenderContext& context_;
    AssetManager& assets_;
    std::filesystem::path folder_, project_, image_;
    std::size_t originalGreenPixels_ = 0;
};

}
