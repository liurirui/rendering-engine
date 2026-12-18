#include "OpenGLGraphViewer.h"
#include "ViewerWindowPresentation.h"
#include <Assets/AssetIdentity.h>
#include <Base/Logger.h>
#include <fstream>

namespace realtimerenderingengine {

void OpenGLGraphViewer::close() {
    panel = {};
    next_ = 0.;
    preview_.reset();
}

bool OpenGLGraphViewer::needsSample(double now) const {
    return panel.visible && !panel.frozen && (panel.requested != panel.captured || now >= next_);
}

std::optional<RenderFrameOptions> OpenGLGraphViewer::inspectionOptions(const RenderFrameOptions& base, bool sample) const {
    if (!panel.visible) return {};
    const auto image = graphImages[panel.requested].image;
    // 速度需要相邻两帧的姿态。没有时域重建或快门时，中断速度导出可能丢失上一帧姿态。
    const bool needsPreviewInputs = sample || image == GraphImage::Velocity;
    // 快照覆盖视口期间，跳过原有的诊断画面。关闭快照后恢复工作台选择。
    if (!needsPreviewInputs && base.temporalDebug == TemporalDebugView::Off && base.froxelFog.debugView == FroxelDebugView::None)
        return {};
    auto options = base;
    options.temporalDebug = TemporalDebugView::Off;
    options.froxelFog.debugView = FroxelDebugView::None;
    if (!needsPreviewInputs) return options;
    switch (image) {
    case GraphImage::Depth: options.exportSceneDepth = true; break;
    case GraphImage::Normal:
    case GraphImage::Roughness: options.exportNormalRoughness = true; break;
    case GraphImage::Velocity: options.exportSceneVelocity = true; break;
    case GraphImage::Reflection:
        if (options.screenSpaceReflection.enabled) options.screenSpaceReflection.exportTrace = true;
        break;
    case GraphImage::Fog: options.froxelFog.debugView = FroxelDebugView::Density; break;
    default: break;
    }
    return options;
}

void OpenGLGraphViewer::begin(GraphProfiler& profiler, OpenGLRenderContext& context, double now) {
    next_ = now + .25;
    panel.captured = panel.requested;
    panel.status.clear();
    panel.image = {};
    panel.timingAvailable = profiler.available();
    preview_.reset();
    auto& inspect = profiler.inspection.emplace();
    inspect.attachment = graphImages[panel.captured].attachment;
    inspect.copy = [this, &context](const Texture2D& source) { preview_ = context.copyPreview(source); };
}

void OpenGLGraphViewer::finish(GraphProfiler& profiler, OpenGLRenderContext& context, const RenderedFrame& frame) {
    auto& inspect = *profiler.inspection;
    panel.snapshot = std::move(inspect.snapshot);
    panel.writer = inspect.copiedPass;
    panel.resource = inspect.copiedResource;
    profiler.inspection.reset();
    panel.scene = frame.sceneExtent;
    panel.display = frame.displayExtent;
    if (!panel.snapshot.frame || !panel.snapshot.error.empty()) {
        preview_.reset();
        panel.status = "本次没有可执行的图";
        return;
    }
    const Texture2D* source = nullptr;
    const auto& option = graphImages[panel.captured];
    switch (option.image) {
    case GraphImage::Final: source = frame.displayColor; break;
    case GraphImage::Depth: source = frame.sceneDepth; break;
    case GraphImage::Normal:
    case GraphImage::Roughness: source = frame.sceneNormalRoughness; break;
    case GraphImage::Velocity: source = frame.sceneVelocity; break;
    case GraphImage::Weight: source = frame.temporalFeedback; break;
    case GraphImage::Ao: source = frame.ambientOcclusion; break;
    case GraphImage::Reflection: source = frame.screenSpaceReflectionTrace; break;
    case GraphImage::Fog: source = frame.froxelDebugColor; break;
    default: break;
    }
    if (source) preview_ = context.copyPreview(*source);
    if (preview_) {
        panel.image = {preview_->width(), preview_->height()};
    } else if (source || panel.writer) panel.status = "缺少可复制的单采样二维附件或复制失败";
    else if (*option.attachment) panel.status = std::string(option.attachment) +
        " 无唯一成功写入，请检查效果开关、阴影模式、复用或 Bloom 层数";
    else if (option.image == GraphImage::Weight) panel.status = "未产生时域反馈，请开启 TAA 并检查历史与回退";
    else if (option.image == GraphImage::Ao) panel.status = "本帧未应用 AO，请检查开关与深度输入";
    else if (option.image == GraphImage::Reflection) panel.status = "无 SSR 追踪输出，请检查开关和后端支持";
    else if (option.image == GraphImage::Fog) panel.status = "无体积雾切片，请检查开关、预算和计算支持";
    else panel.status = "本帧未导出该附件，请检查单采样设置与着色器支持";
}

void OpenGLGraphViewer::save(const std::filesystem::path& parent, glm::ivec2 size,
    const std::vector<std::uint8_t>& rgb) try {
    panel.exportRequested = false;
    const auto& graph = panel.snapshot;
    const auto folder = parent / ("graph-" + std::to_string(graph.frame) + "-" + newPersistentId());
    if (!std::filesystem::create_directory(folder)) throw std::runtime_error("snapshot directory unavailable");
    std::ofstream out(folder / "graph.txt");
    out << "frame " << graph.frame << " view " << graph.view.slot << "/" << graph.view.generation
        << " scene " << panel.scene.x << "x" << panel.scene.y << " display " << panel.display.x << "x" << panel.display.y
        << " gpuMs " << (graph.milliseconds ? std::to_string(*graph.milliseconds) : "--") << '\n';
    out << graphImages[panel.captured].name << " image " << panel.image.x << "x" << panel.image.y;
    if (panel.writer) out << " P" << *panel.writer << " R" << *panel.resource;
    out << " " << panel.status << " " << graph.error << '\n';
    for (std::size_t i = 0; i < graph.passes.size(); ++i) {
        const auto& pass = graph.passes[i];
        out << "P" << i << " " << pass.name << " order " << (pass.order ? std::to_string(*pass.order) : "--")
            << " executed " << pass.executed << " " << pass.result << " ms "
            << (pass.milliseconds ? std::to_string(*pass.milliseconds) : "--") << " depends";
        for (auto dep : pass.dependencies) out << " P" << dep;
        out << '\n';
        for (const auto& use : pass.uses) out << "  " << graphUseText(use) << '\n';
    }
    for (std::size_t i = 0; i < graph.resources.size(); ++i) {
        const auto& resource = graph.resources[i];
        out << "R" << i << " " << resource.name << (resource.transient ? " transient " : " import ")
            << graphResourceText(resource) << " schedule ";
        if (resource.first) out << *resource.first << "-" << *resource.last;
        else out << "--";
        out << '\n';
    }
    out.close();
    if (!out) throw std::runtime_error("snapshot write failed");
    if (!rgb.empty()) writeViewerWindowSnapshot(folder / "preview.ppm", size, rgb);
    panel.exportStatus = folder.u8string();
    Logger::Info("Graph snapshot " + panel.exportStatus);
} catch (const std::exception& error) {
    panel.exportStatus = std::string("导出失败 ") + error.what();
    Logger::Error(panel.exportStatus);
}

}
