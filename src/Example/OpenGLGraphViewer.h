#pragma once

#include <Application/ViewerGraph.h>
#include <RHI/OpenGL/OpenGLRenderContext.h>
#include <Renderer/Renderer.h>
#include <filesystem>
#include <optional>

namespace realtimerenderingengine {

// 窗口宿主持有独立的预览纹理。编辑器只借用面板数据，图和资源池都不持有窗口引用。
class OpenGLGraphViewer {
public:
    ViewerGraph panel;
    void close();
    bool needsSample(double now) const;
    void begin(GraphProfiler& profiler, OpenGLRenderContext& context, double now);
    void finish(GraphProfiler& profiler, OpenGLRenderContext& context, const RenderedFrame& frame);
    // 无需覆盖时沿用工作台参数，覆盖只对本帧生效。
    std::optional<RenderFrameOptions> inspectionOptions(const RenderFrameOptions& base, bool sample) const;
    const Texture2D* preview() const { return preview_.get(); }
    void save(const std::filesystem::path& parent, glm::ivec2 size, const std::vector<std::uint8_t>& rgb);
private:
    double next_ = 0.;
    std::unique_ptr<Texture2D> preview_;
};

}
