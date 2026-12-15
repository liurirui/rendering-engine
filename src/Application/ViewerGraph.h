#pragma once

#include <Renderer/RenderGraph/GraphProfiler.h>
#include <array>
#include <sstream>

namespace realtimerenderingengine {

enum class GraphImage { Final, Depth, Normal, Roughness, Velocity, Weight, Shadow, Cascade, LocalShadow,
    Ao, Reflection, Fog, Bloom0, Bloom1, Bloom2, Bloom3, Bloom4 };

struct GraphImageOption {
    GraphImage image;
    const char* name;
    int mode; // 与 screen_present.frag 的 previewMode 对应。
    const char* attachment = ""; // 图内临时附件须在归还前复制，其余取 Renderer 的正式导出。
};

inline constexpr GraphImageOption graphImages[] = {
    {GraphImage::Final, "最终色", 0}, {GraphImage::Depth, "深度 (反向四次根)", 1},
    {GraphImage::Normal, "法线 (八面体 RG)", 2}, {GraphImage::Roughness, "粗糙度", 3},
    {GraphImage::Velocity, "速度 (UV × 10)", 4}, {GraphImage::Weight, "TAA 历史权重", 5},
    {GraphImage::Shadow, "方向光阴影", 5, "shadow.depth"},
    {GraphImage::Cascade, "级联阴影", 5, "shadow.directional-atlas"},
    {GraphImage::LocalShadow, "局部阴影", 5, "shadow.local-atlas"},
    {GraphImage::Ao, "AO 可见度", 5}, {GraphImage::Reflection, "SSR 命中辐亮度", 6},
    {GraphImage::Fog, "体积雾密度切片", 0},
    {GraphImage::Bloom0, "Bloom ↓ 0", 6, "post.bloom-down-0"},
    {GraphImage::Bloom1, "Bloom ↓ 1", 6, "post.bloom-down-1"},
    {GraphImage::Bloom2, "Bloom ↓ 2", 6, "post.bloom-down-2"},
    {GraphImage::Bloom3, "Bloom ↓ 3", 6, "post.bloom-down-3"},
    {GraphImage::Bloom4, "Bloom ↓ 4", 6, "post.bloom-down-4"}
};

inline std::string graphResourceText(const GraphResourceInfo& r) {
    if (r.bufferBytes) return std::to_string(r.bufferBytes) + " B";
    const auto& t = r.texture;
    constexpr const char* formats[] = {"RGBA8", "RGBA8 sRGB", "BGRA8", "BGRA8 sRGB", "RG16F", "RGBA16F",
        "RGBA32F", "D24", "D24S8", "R8"};
    const auto index = static_cast<std::size_t>(t.format);
    std::ostringstream out;
    out << t.width << "x" << t.height;
    if (t.kind == TextureKind::ThreeD) out << "x" << t.depth;
    if (t.kind == TextureKind::Cube) out << " Cube";
    out << " " << (index < std::size(formats) ? formats[index] : "?") << " mip " << textureMipCount(t) << " " << t.samples << "x";
    return out.str();
}

inline std::string graphUseText(const GraphUseInfo& use) {
    std::ostringstream out;
    out << (use.access == RenderGraphAccess::Read ? "读" : use.access == RenderGraphAccess::Write ? "写" : "读写")
        << " R" << use.resource << " " << use.range;
    if (use.optional) out << " 可选";
    if (use.producer) out << " 指定 P" << *use.producer;
    if (!use.bound) out << " 未就绪";
    if (!use.before.empty()) out << "  " << use.before << " -> " << use.after;
    return out.str();
}

struct ViewerGraph {
    bool visible = false, frozen = false, exportRequested = false;
    std::size_t requested = 0, captured = 0;
    GraphSnapshot snapshot;
    glm::ivec2 scene{0}, display{0}, image{0};
    std::string status, exportStatus;
    // 保存带名称的选择键。图发生变化时找不到完全匹配的项，要求重新选择。
    std::string passSelection, resourceSelection;
    std::optional<std::size_t> writer, resource;
    bool timingAvailable = false;

    // GPU 标签晚于元数据返回，只有整帧身份与阶段标识匹配时才能补入耗时。
    void match(const GpuGraphSample& gpu) {
        if (!gpu.milliseconds || snapshot.frame != gpu.hostFrame || !(snapshot.view == gpu.view)) return;
        snapshot.milliseconds = gpu.milliseconds;
        for (const auto& pass : gpu.passes)
            if (pass.index < snapshot.passes.size() && snapshot.passes[pass.index].name == pass.name)
                snapshot.passes[pass.index].milliseconds = pass.milliseconds;
    }
};

}
