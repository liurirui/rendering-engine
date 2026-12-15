#pragma once

#include <RHI/RenderContext.h>
#include "GraphInspection.h"
#include <Renderer/RenderFrameOptions.h>
#include <array>
#include <string>
#include <vector>

namespace realtimerenderingengine {

struct GpuPassSample {
    std::size_t index;
    std::string name;
    std::optional<double> milliseconds;
};

struct GpuGraphSample {
    std::uint64_t hostFrame = 0;
    RenderViewId view;
    std::optional<double> milliseconds;
    std::vector<GpuPassSample> passes;
};

// 由设备线程持有，必须先于上下文析构。每个连续的视图流独占一个实例。
// 使用独立的时间戳对，不消费动态分辨率或体积雾的反馈队列。
class GraphProfiler {
public:
    explicit GraphProfiler(RenderContext& context) : context_(context), graph_(context.createFrameGpuTimer()) {}

    // 每次录制前传入唯一递增的宿主帧号。旧查询可继续回收，但不会填入另一帧或另一视图。
    void prepare(std::uint64_t frame, RenderViewId view) {
        if (!(view_ == view)) reset();
        view_ = view;
        collect();
        frame_ = frame;
        if (available() && current().hostFrame) ++discarded_;
        current() = {frame, view};
    }

    void reset() {
        if (inspection) inspection->snapshot = {};
        pending_ = {};
        latest_ = {};
        discarded_ = 0;
    }

    // 只有请求图诊断时才采集声明与版本，不改变导出、裁剪或资源池租期。
    std::optional<GraphInspection> inspection;
    // 冻结或降低图诊断采样频率时仍可回收已录制的帧，无需发起新查询。
    void poll() { collect(); }
    RenderViewId view() const { return view_; }
    bool available() const { return graph_ != nullptr; }
    std::uint64_t discarded() const { return discarded_; }
    const GpuGraphSample& latest() const { return latest_; }
    std::uint64_t frame() const { return frame_; }
    FrameGpuTimer* graphTimer() { return graph_.get(); }

    FrameGpuTimer* passTimer(std::size_t index, const std::string& name) {
        if (!graph_) return nullptr;
        auto& passes = current().passes;
        const auto slot = passes.size();
        passes.push_back({index, name});
        // 只给实际执行的前 64 个阶段分配查询，按执行序号复用，图内索引与名称跟随原帧保存。
        if (slot >= 64) return nullptr;
        if (slot == timers_.size()) timers_.push_back(context_.createPassGpuTimer());
        return timers_[slot].get();
    }

private:
    GpuGraphSample& current() { return pending_[frame_ % pending_.size()]; }

    void collect() {
        if (!graph_) return;
        // 先轮询整图结束标记，再轮询其内部各段，仅合并相同标签的结果。
        while (auto value = graph_->poll()) {
            auto& entry = pending_[value->tag % pending_.size()];
            if (entry.hostFrame == value->tag) entry.milliseconds = value->milliseconds;
        }
        for (std::size_t i = 0; i < timers_.size(); ++i) {
            if (!timers_[i]) continue;
            while (auto value = timers_[i]->poll()) {
                auto& entry = pending_[value->tag % pending_.size()];
                if (entry.hostFrame == value->tag && i < entry.passes.size())
                    entry.passes[i].milliseconds = value->milliseconds;
            }
        }
        for (auto& entry : pending_) {
            if (!entry.milliseconds) continue;
            if (entry.hostFrame > latest_.hostFrame) latest_ = std::move(entry);
            entry = {};
        }
    }

    RenderContext& context_;
    std::unique_ptr<FrameGpuTimer> graph_;
    std::vector<std::unique_ptr<FrameGpuTimer>> timers_;
    // 限制诊断元数据的寿命。查询槽满、失败或过晚返回的整帧在覆盖时计为丢弃。
    std::array<GpuGraphSample, 8> pending_;
    GpuGraphSample latest_;
    RenderViewId view_;
    std::uint64_t frame_ = 0, discarded_ = 0;
};

}
