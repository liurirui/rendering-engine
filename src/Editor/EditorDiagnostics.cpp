#include "EditorPanels.h"
#include "WorkbenchText.h"

#include <Application/ViewerGraph.h>
#include <Application/ViewerMemory.h>
#include <Application/ViewerProfiler.h>
#include <Engine/Assets/AssetManager.h>
#include <Engine/Base/Logger.h>
#include <Engine/Renderer/RenderQueue.h>
#include <Engine/Renderer/Renderer.h>
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace realtimerenderingengine {
namespace {
void drawFrameProfile(EditorWindowControls& controls, RenderFrameOptions& options) {
    controls.sampleProfiler = true;
    auto& profiler = *controls.profiler;
    const bool zh = chineseUi();
    const char* action = profiler.frozen() ? (zh ? "恢复" : "Resume") : (zh ? "冻结" : "Freeze");
    if (ImGui::SmallButton(action)) profiler.toggleFreeze();
    ImGui::SameLine();
    if (ImGui::SmallButton(zh ? "重置" : "Reset")) controls.resetProfiler = true;
    const auto& p = profiler.display();
    const auto& cpu = p.cpu;
    if (!cpu.frame) {
        ImGui::TextDisabled(uiText("Sampling FPS"));
        return;
    }
    const auto number = [](std::uint64_t n) { return static_cast<unsigned long long>(n); };
    ImGui::TextWrapped(zh ? "宿主 #%llu  %s  %ux" : "Host #%llu  %s  %ux",
        number(cpu.frame), upscalerModeText(cpu.upscaler), cpu.samples);
    ImGui::TextWrapped(uiText("Scene %d x %d  |  Display %d x %d"), cpu.scene.x, cpu.scene.y, cpu.display.x, cpu.display.y);
    if (p.count) {
        const auto ms = p.percentiles();
        ImGui::TextWrapped(zh ? "%.1f FPS · 最近 %d 个呈现间隔" : "%.1f FPS · last %d presents", p.fps(), p.count);
        ImGui::PlotLines("##present", p.intervals.data(), p.count, p.next % p.count, nullptr, 0.f, FLT_MAX, {-1, 50});
        ImGui::TextWrapped("P50 %.2f  P95 %.2f  P99 %.2f ms", ms[0], ms[1], ms[2]);
    }
    ImGui::Separator();
    ImGui::TextWrapped(zh ? "CPU 墙钟 (ms)  更新 %.2f  编辑器 %.2f" : "CPU wall (ms)  Update %.2f  Editor %.2f",
        cpu.update, cpu.editor);
    ImGui::TextWrapped(zh ? "渲染 %.2f (含提取 %.2f)  屏幕 %.2f" : "Render %.2f (incl. extract %.2f)  Screen %.2f",
        cpu.render, cpu.extraction, cpu.screen);
    ImGui::TextWrapped(zh ? "交换含等待 %.2f  上帧限帧 %.2f" : "Swap incl. wait %.2f  Prior limiter %.2f", cpu.swap, cpu.limit);
    if (!cpu.detailed) {
        ImGui::TextDisabled(zh ? "等待详细采样" : "Waiting for detail");
        return;
    }
    const auto& d = cpu.draws;
    ImGui::BeginDisabled(profiler.frozen());
    ImGui::Checkbox(zh ? "GPU 实例化" : "GPU instancing", &options.enableInstancing);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::SmallButton(zh ? "记录对照帧" : "Mark frame")) profiler.markReference();
    ImGui::BeginDisabled(profiler.frozen());
    ImGui::SliderFloat(zh ? "LOD 误差 (像素)" : "LOD error (px)", &options.lodErrorPixels, 0.f, 12.f, "%.1f");
    ImGui::EndDisabled();
    ImGui::TextWrapped(zh ? "已简化 %u / %u 项 · 设为 0 保留原级别" :
        "Simplified %u / %u items · 0 keeps original", cpu.simplifiedItems, cpu.lodCandidates);
    ImGui::TextWrapped(zh ? "采样帧请求%s · 实例批次 %llu · 覆盖 %llu 项" :
        "Request %s · %llu batches · %llu items",
        cpu.instancingRequested ? (zh ? "开启" : "on") : (zh ? "关闭" : "off"),
        number(cpu.instancedDraws), number(cpu.batchedItems));
    if (const auto& ref = profiler.reference()) {
        ImGui::TextWrapped(zh ? "对照 #%llu · %d×%d · 绘制 %llu · 渲染 %.2f ms" :
            "Ref #%llu · %dx%d · %llu draws · render %.2f ms",
            number(ref->frame), ref->scene.x, ref->scene.y, number(ref->draws.calls), ref->render);
        ImGui::TextDisabled(zh ? "固定机位、画质与尺寸后比较" : "Match camera, quality and size");
    }
    ImGui::TextWrapped(zh ? "绘制 %llu (含间接 %llu)" : "Draws %llu (incl. indirect %llu)", number(d.calls), number(d.indirect));
    ImGui::TextWrapped(zh ? "直接绘制 · 实例 %llu  顶点 %llu  索引 %llu  三角形 %llu" :
        "Direct · Instances %llu  Vertices %llu  Indices %llu  Triangles %llu",
        number(d.instances), number(d.vertices), number(d.indices), number(d.triangles));
    ImGui::TextWrapped(zh ? "程序切换 %llu  目标切换 %llu" : "Program changes %llu  Target changes %llu",
        number(d.programChanges), number(d.targetChanges));
    ImGui::Separator();
    const auto& gpu = p.gpu;
    if (!p.gpuAvailable) ImGui::TextDisabled(zh ? "GPU 计时不可用" : "GPU timing unavailable");
    else {
        ImGui::TextWrapped(zh ? "GPU 整图丢弃 %llu" : "Dropped graphs %llu", number(p.discarded));
        if (!gpu.milliseconds) ImGui::TextDisabled(zh ? "等待 GPU 样本" : "GPU pending");
        else {
            ImGui::TextWrapped(zh ? "GPU #%llu  %.2f ms  延迟 %llu 帧" : "GPU #%llu  %.2f ms  age %llu",
                number(gpu.hostFrame), *gpu.milliseconds, number(cpu.frame - gpu.hostFrame));
            if (ImGui::CollapsingHeader(zh ? "阶段耗时 (ms)" : "Pass times (ms)", ImGuiTreeNodeFlags_DefaultOpen)) {
                for (const auto& pass : gpu.passes) {
                    if (pass.milliseconds) ImGui::TextWrapped("[%zu] %.3f  %s", pass.index, *pass.milliseconds, pass.name.c_str());
                    else ImGui::TextWrapped("[%zu] --  %s", pass.index, pass.name.c_str());
                }
            }
        }
    }
    ImGui::Separator();
}

void drawMemory(EditorWindowControls& controls, const AssetManager& assets) {
    controls.sampleMemory = true;
    const auto& memory = *controls.memory;
    const auto& s = memory.sample;
    const bool zh = chineseUi();
    if (!s.frame) {
        ImGui::TextDisabled(zh ? "等待采样" : "Waiting for sample");
        return;
    }

    if (ImGui::SmallButton(zh ? "设为基准" : "Set baseline")) controls.setMemoryBaseline = true;
    ImGui::SameLine();
    ImGui::Text("#%llu", static_cast<unsigned long long>(s.frame));
    const auto& base = memory.baseline ? *memory.baseline : s;
    if (const auto* queue = assets.modelRequests()) {
        const auto& frame = queue->lastFrame();
        const auto& limit = queue->limits();
        constexpr double mib = 1024. * 1024.;
        ImGui::TextWrapped(zh ? "模型队列 %zu · 已解码 %.1f / %.0f MiB · 峰值 %.1f" :
            "Queue %zu · decoded %.1f / %.0f MiB · peak %.1f",
            frame.queueDepth, frame.payloadBytes / mib, limit.decoded / mib, frame.peakPayloadBytes / mib);
        ImGui::TextWrapped(zh ? "暂存 %.1f / %.0f MiB · 单帧上传峰值 %.1f MiB" :
            "Staging %.1f / %.0f MiB · peak upload/frame %.1f MiB",
            frame.inFlightBytes / mib, limit.staging / mib, frame.peakFrameBytes / mib);
        ImGui::TextWrapped(zh ? "上次交付后缓存 %.1f / %.0f MiB · 已回收 %.1f MiB" :
            "Cache at delivery %.1f / %.0f MiB · reclaimed %.1f MiB",
            frame.cacheBytes / mib, limit.cache / mib, frame.reclaimedBytes / mib);
        ImGui::TextWrapped(zh ? "解码拒绝 %zu · 单笔超帧预算 %zu" :
            "Decode rejections %zu · oversized uploads %zu", frame.payloadRejections, frame.oversizedTotal);
    }
    if (memory.baseline) {
        ImGui::SameLine();
        ImGui::Text(zh ? "基准 #%llu" : "Base #%llu", static_cast<unsigned long long>(base.frame));
    }
    if (ImGui::BeginTable("##memory", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn(zh ? "统计范围" : "Scope", ImGuiTableColumnFlags_WidthStretch, 1.6f);
        ImGui::TableSetupColumn(zh ? "当前" : "Now", ImGuiTableColumnFlags_WidthStretch, 1.f);
        ImGui::TableSetupColumn(zh ? "差值" : "Delta", ImGuiTableColumnFlags_WidthStretch, 1.f);
        ImGui::TableHeadersRow();
        const auto printBytes = [](double bytes, bool sign) {
            const bool mib = std::abs(bytes) >= 1048576.;
            const bool kib = !mib && std::abs(bytes) >= 1024.;
            ImGui::Text(sign ? "%+.2f %s" : "%.2f %s", bytes / (mib ? 1048576. : kib ? 1024. : 1.),
                mib ? "MiB" : kib ? "KiB" : "B");
        };
        const auto row = [&](const char* label, std::size_t value, std::size_t prior, bool compare = true) {
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", label);
            ImGui::TableNextColumn();
            printBytes(double(value), false);
            ImGui::TableNextColumn();
            if (memory.baseline && compare) printBytes(double(value) - double(prior), true);
            else ImGui::TextDisabled("--");
        };
        if (s.process) {
            row(zh ? "进程工作集" : "Working set", s.process->workingSet,
                base.process ? base.process->workingSet : 0, bool(base.process));
            row(zh ? "私有提交" : "Private commit", s.process->privateCommit,
                base.process ? base.process->privateCommit : 0, bool(base.process));
        }
        const auto& a = s.assets;
        const auto& b = base.assets;
        row(zh ? "项目 CPU 估算" : "Project CPU", a.total(), b.total());
        row(zh ? "几何" : "Geometry", a.geometry, b.geometry);
        row("BVH", a.bvh, b.bvh);
        row(zh ? "关节与形变" : "Skin / morph", a.deformation, b.deformation);
        row(zh ? "动画轨" : "Tracks", a.animation, b.animation);
        row(zh ? "编码图像" : "Encoded", a.encoded, b.encoded);
        row(zh ? "解码图像" : "Decoded", a.decoded, b.decoded);
        row(zh ? "另列上传暂存" : "Staging (extra)", a.staging, b.staging);
        row(zh ? "GL 逻辑估算" : "GL logical", s.device.current, base.device.current);
        const auto device = [&](const char* label, StorageClass kind) {
            row(label, s.device.get(kind), base.device.get(kind));
        };
        device(zh ? "二维纹理" : "2D", StorageClass::Texture2D);
        device(zh ? "立方图" : "Cube", StorageClass::Cube);
        device(zh ? "三维纹理" : "3D", StorageClass::Volume);
        device(zh ? "多采样" : "MSAA", StorageClass::Multisample);
        device(zh ? "顶点缓冲" : "Vertex", StorageClass::Vertex);
        device(zh ? "索引缓冲" : "Index", StorageClass::Index);
        device(zh ? "通用缓冲" : "Buffers", StorageClass::Buffer);
        device(zh ? "参数缓冲" : "Uniform", StorageClass::Uniform);
        const auto& r = s.renderer;
        const auto& old = base.renderer;
        row(zh ? "其中场景附件" : "Incl. scene", r.scene, old.scene);
        row(zh ? "其中阴影" : "Incl. shadows", r.shadows, old.shadows);
        row(zh ? "其中场景历史" : "Incl. history", r.sceneHistory, old.sceneHistory);
        row(zh ? "其中体积雾" : "Incl. fog", s.fogImages, base.fogImages);
        row(zh ? "其中图池借出" : "Incl. pool active", r.poolInUse, old.poolInUse);
        row(zh ? "其中图池空闲" : "Incl. pool idle", r.poolIdle, old.poolIdle);
        ImGui::EndTable();
    }
    if (!s.process) ImGui::TextDisabled(zh ? "进程读数不可用" : "Process counters unavailable");
    ImGui::TextWrapped(zh ? "GL 逻辑峰值 %.2f MiB，实际显存未知。各口径不能相加。" :
        "GL logical peak %.2f MiB. Driver residency unknown. Do not sum scopes.", s.device.peak / 1048576.);
    ImGui::TextWrapped(zh ? "模型 %zu，网格 %zu。仅计缓存、场景和已移交的有效数组。未计后台作业 %zu 个。" :
        "%zu models, %zu meshes. Payloads from cache, scene and published work. %zu unfinished jobs excluded.",
        s.assets.models, s.assets.meshes, s.assets.pendingWorkers);
}

void drawGraphSnapshot(ViewerGraph& panel) {
    const auto& graph = panel.snapshot;
    if (!graph.frame) {
        ImGui::TextWrapped("%s", panel.status.empty() ? "等待下一帧" : panel.status.c_str());
        return;
    }
    if (ImGui::SmallButton(panel.frozen ? "恢复快照" : "冻结快照")) panel.frozen = !panel.frozen;
    ImGui::SameLine();
    if (ImGui::SmallButton("导出快照")) panel.exportRequested = true;
    ImGui::BeginDisabled(panel.frozen);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##graphImage", graphImages[panel.requested].name)) {
        for (std::size_t i = 0; i < std::size(graphImages); ++i) {
            if (ImGui::Selectable(graphImages[i].name, panel.requested == i)) panel.requested = i;
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    ImGui::TextWrapped("帧 #%llu  视图 %llu/%llu  %s  %dx%d", static_cast<unsigned long long>(graph.frame),
        static_cast<unsigned long long>(graph.view.slot), static_cast<unsigned long long>(graph.view.generation),
        graphImages[panel.captured].name, panel.image.x, panel.image.y);
    ImGui::TextWrapped("场景 %dx%d · 显示 %dx%d", panel.scene.x, panel.scene.y, panel.display.x, panel.display.y);
    if (panel.writer) ImGui::Text("P%zu -> R%zu", *panel.writer, *panel.resource);
    if (!panel.exportStatus.empty()) ImGui::TextWrapped("上次导出 %s", panel.exportStatus.c_str());
    if (panel.captured != panel.requested) ImGui::TextDisabled("切换中");
    if (!panel.status.empty()) ImGui::TextWrapped("%s", panel.status.c_str());
    if (!graph.error.empty()) ImGui::TextWrapped("%s", graph.error.c_str());
    if (graph.milliseconds) ImGui::Text("GPU %.3f ms", *graph.milliseconds);
    else ImGui::TextDisabled(panel.timingAvailable ? "等待 GPU 或本帧无样本" : "GPU 计时不可用");

    // 同名阶段的登记编号与输出共同标识选择，避免缩减 Bloom 层数后误指向另一个阶段。
    const auto passKey = [&](std::size_t i) {
        const auto& pass = graph.passes[i];
        auto text = "P" + std::to_string(i) + " " + pass.name;
        for (const auto& use : pass.uses)
            if (use.access != RenderGraphAccess::Read) text += " / " + graph.resources[use.resource].name;
        return text;
    };
    const auto resourceKey = [&](std::size_t i) { return "R" + std::to_string(i) + " " + graph.resources[i].name; };
    const auto select = [](const char* id, std::size_t count, std::string& key, const auto& label, std::size_t initial) {
        if (key.empty() && initial < count) key = label(initial);
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo(id, key.c_str())) {
            for (std::size_t i = 0; i < count; ++i) {
                const auto item = label(i);
                ImGui::PushID(int(i));
                if (ImGui::Selectable(item.c_str(), item == key)) key = item;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        for (std::size_t i = 0; i < count; ++i) if (label(i) == key) return i;
        ImGui::TextDisabled(count ? "选择已失效，请重新选择" : "无记录");
        return count;
    };
    if (panel.writer && ImGui::SmallButton("定位画面来源")) {
        panel.passSelection = passKey(*panel.writer);
        panel.resourceSelection = resourceKey(*panel.resource);
    }
    ImGui::TextDisabled("阶段 · 登记编号 / 写入目标");
    const auto p = select("##graphPass", graph.passes.size(), panel.passSelection, passKey, panel.writer.value_or(0));
    if (p < graph.passes.size()) {
        const auto& pass = graph.passes[p];
        const auto order = pass.order ? std::to_string(*pass.order) : "--";
        ImGui::TextWrapped("调度 %s · %s · %s", order.c_str(), pass.executed ? "已调用" : "未调用", pass.result.c_str());
        if (pass.milliseconds) ImGui::Text("%.3f ms", *pass.milliseconds);
        else ImGui::TextDisabled("耗时 --");
        std::string parents;
        for (auto dep : pass.dependencies) parents += " P" + std::to_string(dep);
        ImGui::TextWrapped("编译依赖%s", parents.empty() ? " 无" : parents.c_str());
        for (const auto& use : pass.uses) {
            ImGui::TextWrapped("%s  %s", graph.resources[use.resource].name.c_str(), graphUseText(use).c_str());
        }
    }
    ImGui::TextDisabled("资源 · 登记编号 / 名称");
    const auto r = select("##graphResource", graph.resources.size(), panel.resourceSelection,
        resourceKey, panel.resource.value_or(0));
    if (r < graph.resources.size()) {
        const auto& resource = graph.resources[r];
        ImGui::TextWrapped("%s  %s", resource.transient ? "临时" : "导入", graphResourceText(resource).c_str());
        if (resource.first) ImGui::Text("调度首末 %zu - %zu", *resource.first, *resource.last);
        else ImGui::TextDisabled("未调度");
        for (std::size_t i = 0; i < graph.passes.size(); ++i) {
            for (const auto& use : graph.passes[i].uses) {
                if (use.resource == r)
                    ImGui::TextWrapped("P%zu %s  %s", i, graph.passes[i].result.c_str(), graphUseText(use).c_str());
            }
        }
    }
}

}

void EditorUI::drawProfiler(PanelContext& ui) {
    auto* controls = ui.windowControls;
    auto& renderer = ui.renderer;
    auto& assetManager = ui.assets;
    auto& options = ui.options;
    if (controls && controls->memory) {
        const bool zh = chineseUi();
        if (ImGui::RadioButton(zh ? "性能" : "Performance", !memoryPage_)) memoryPage_ = false;
        ImGui::SameLine();
        if (ImGui::RadioButton(zh ? "内存" : "Memory", memoryPage_)) memoryPage_ = true;
        if (memoryPage_) {
            drawMemory(*controls, assetManager);
            return;
        }
    }
    if (controls && controls->profiler) {
        drawFrameProfile(*controls, options);
        if (controls->profiler->frozen()) return;
    }
    if (ImGui::CollapsingHeader(uiText("Render Statistics"), ImGuiTreeNodeFlags_DefaultOpen)) {
        const RenderStats& stats = renderer.getRenderStats();
        ImGui::Text(uiText("Submitted: %u"), stats.submittedItems);
        ImGui::Text(uiText("Visible: %u"), stats.visibleItems);
        for (const auto& issue : stats.missingUVs) ImGui::TextWrapped(uiText("Missing UV  %s"), issue.c_str());
        ImGui::Text(uiText("Culled: %u"), stats.culledItems);
        ImGui::Text(uiText("Invalid Bounds: %u"), stats.invalidBoundsItems);
        ImGui::Text(uiText("Shadow / Opaque / Transparent: %u / %u / %u"),
            stats.shadowItems, stats.opaqueItems, stats.transparentItems);
        ImGui::Text(uiText("Visible Triangles: %llu"), static_cast<unsigned long long>(stats.visibleTriangles));
    }
    if (ImGui::CollapsingHeader(uiText("Shader System"))) {
        const ShaderLibraryStats stats = assetManager.getShaderLibrary().getStats();
        ImGui::Text(uiText("Techniques: %llu"), static_cast<unsigned long long>(stats.techniqueCount));
        ImGui::Text(uiText("Programs / Variants: %llu / %llu"),
            static_cast<unsigned long long>(stats.programCount),
            static_cast<unsigned long long>(stats.variantCount));
        ImGui::Text(uiText("Reload Success / Failed: %llu / %llu"),
            static_cast<unsigned long long>(stats.successfulReloads),
            static_cast<unsigned long long>(stats.failedReloads));
        if (ImGui::Button(uiText("Reload Shaders"))) assetManager.getShaderLibrary().requestReload();
    }
}

void EditorUI::drawGraph(PanelContext& ui) {
    auto* controls = ui.windowControls;
    auto& renderer = ui.renderer;
    if (controls && controls->graph) {
        controls->inspectGraph = controls->graph->visible;
        ImGui::Checkbox("启用帧图快照", &controls->inspectGraph);
        if (controls->inspectGraph) {
            drawGraphSnapshot(*controls->graph);
            return;
        }
    }
    const RenderGraph::Stats& stats = renderer.getLastRenderGraphStats();
    ImGui::Text(uiText("Passes: %llu"), static_cast<unsigned long long>(stats.passCount));
    ImGui::Text(uiText("Skipped / Failed: %llu / %llu"),
        static_cast<unsigned long long>(stats.skippedPassCount),
        static_cast<unsigned long long>(stats.failedPassCount));
    ImGui::Text(uiText("Resources (Imported / Transient): %llu (%llu / %llu)"),
        static_cast<unsigned long long>(stats.resourceCount),
        static_cast<unsigned long long>(stats.importedResourceCount),
        static_cast<unsigned long long>(stats.transientResourceCount));
    const RenderTargetPool::Stats& poolStats = renderer.getRenderTargetPoolStats();
    ImGui::Text(uiText("Transient Pool: %llu targets, %llu in use, reuse %llu / acquire %llu"),
        static_cast<unsigned long long>(poolStats.totalTargets),
        static_cast<unsigned long long>(poolStats.inUseTargets),
        static_cast<unsigned long long>(poolStats.reuseCount),
        static_cast<unsigned long long>(poolStats.acquireCount));
    constexpr double bytesPerMiB = 1024.0 * 1024.0;
    ImGui::Text(uiText("Estimated pool attachments (MiB)"));
    ImGui::Text(uiText("In use %.2f  |  Peak in use %.2f  |  Allocated %.2f"),
        poolStats.estimatedInUseBytes / bytesPerMiB, poolStats.peakEstimatedInUseBytes / bytesPerMiB,
        poolStats.estimatedBytes / bytesPerMiB);
}

void EditorUI::drawConsole() {
    const auto& path = Logger::GetLogFilePath();
    ImGui::TextWrapped("%s", path.c_str());
    // 只在页签可见时取末尾 16 KiB，跳过被截断的首行。
    if (ImGui::GetTime() >= nextLogRefresh_) {
        nextLogRefresh_ = ImGui::GetTime() + .5;
        std::ifstream log(std::filesystem::u8path(path), std::ios::binary | std::ios::ate);
        if (!log) consoleTail_ = uiText("Cannot read log");
        else {
            const auto start = (std::max)(std::streamoff(0), std::streamoff(log.tellg()) - 16384);
            log.seekg(start);
            if (start) log.ignore(16384, '\n');
            consoleTail_.assign(std::istreambuf_iterator<char>(log), {});
        }
    }
    ImGui::TextUnformatted(consoleTail_.c_str());
}

}
