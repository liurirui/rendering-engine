#pragma once

#include <cstdint>

namespace realtimerenderingengine {

// 统计一个宿主区间内通过 RHI 发出的绘制。间接命令只计调用和状态，避免同步读取 GPU 参数。
struct DrawStatistics {
    std::uint64_t calls = 0, indirect = 0;
    std::uint64_t vertices = 0, indices = 0, triangles = 0, instances = 0;
    std::uint64_t programChanges = 0, targetChanges = 0;
};

class DrawCounter {
public:
    void record(unsigned program, unsigned target, bool indexed, unsigned count, bool triangles, bool indirect = false, std::uint64_t instances = 1) {
        // 比较相邻绘制实际使用的程序和绘制帧缓冲，首次绑定及中间未参与绘制的绑定不计。
        if (stats_.calls) {
            stats_.programChanges += program != lastProgram_;
            stats_.targetChanges += target != lastTarget_;
        }
        lastProgram_ = program;
        lastTarget_ = target;
        ++stats_.calls;
        if (indirect) {
            ++stats_.indirect;
            return;
        }
        stats_.instances += instances;
        (indexed ? stats_.indices : stats_.vertices) += count * instances;
        if (triangles) stats_.triangles += (count / 3) * instances;
    }
    const DrawStatistics& stats() const { return stats_; }
private:
    DrawStatistics stats_;
    unsigned lastProgram_ = 0, lastTarget_ = 0;
};

}
