#pragma once

#include <Renderer/RenderGraph/GraphProfiler.h>
#include <RHI/DrawStatistics.h>
#include <algorithm>
#include <cmath>
#include <numeric>

namespace realtimerenderingengine {

struct ViewerFrameCosts {
    std::uint64_t frame = 0;
    glm::ivec2 scene{0}, display{0};
    unsigned samples = 1;
    UpscalerMode upscaler = UpscalerMode::Spatial;
    DrawStatistics draws;
    bool detailed = false;
    // 墙钟毫秒。提取包含在渲染中；交换可能阻塞，限帧归入下一次呈现间隔。
    double update = 0., extraction = 0., render = 0., editor = 0., screen = 0., swap = 0., limit = 0.;
    // 统计实际执行的实例批次。相同对象进入多个渲染阶段时分别计数。
    bool instancingRequested = false;
    std::uint64_t instancedDraws = 0, batchedItems = 0;
    std::uint32_t lodCandidates = 0, simplifiedItems = 0;
};

struct ViewerProfile {
    static constexpr int capacity = 120;
    std::array<float, capacity> intervals{};
    int count = 0, next = 0;
    ViewerFrameCosts cpu;
    GpuGraphSample gpu;
    std::uint64_t discarded = 0;
    bool gpuAvailable = false;

    double fps() const {
        const double ms = std::accumulate(intervals.begin(), intervals.begin() + count, 0.);
        return ms > 0. ? count * 1000. / ms : 0.;
    }
    std::array<float, 3> percentiles() const {
        if (!count) return {};
        auto sorted = intervals;
        std::sort(sorted.begin(), sorted.begin() + count);
        const auto rank = [&](int p) { return sorted[(count * p + 99) / 100 - 1]; };
        return {rank(50), rank(95), rank(99)};
    }
};

// 冻结只保留分析器显示的快照，宿主和状态栏继续采样。暂停窗口或切换视图时丢弃跨界间隔。
class ViewerProfiler {
public:
    void presented(double seconds, const ViewerFrameCosts& frame) {
        if (previous_ && seconds > *previous_) {
            live_.intervals[live_.next] = static_cast<float>((seconds - *previous_) * 1000.);
            live_.next = (live_.next + 1) % ViewerProfile::capacity;
            live_.count = (std::min)(live_.count + 1, ViewerProfile::capacity);
        }
        previous_ = seconds;
        live_.cpu = frame;
    }

    void updateGpu(const GraphProfiler& profiler) {
        live_.gpuAvailable = profiler.available();
        live_.discarded = profiler.discarded();
        live_.gpu = profiler.latest();
    }

    void reset() { *this = {}; }
    void toggleFreeze() {
        if (frozen_) frozen_.reset();
        else frozen_ = live_;
    }
    bool frozen() const { return frozen_.has_value(); }
    const ViewerProfile& display() const { return frozen_ ? *frozen_ : live_; }
    const ViewerProfile& live() const { return live_; }
    void markReference() {
        if (display().cpu.detailed) reference_ = display().cpu;
    }
    const std::optional<ViewerFrameCosts>& reference() const { return reference_; }

private:
    std::optional<double> previous_;
    ViewerProfile live_;
    std::optional<ViewerProfile> frozen_;
    std::optional<ViewerFrameCosts> reference_;
};

}
