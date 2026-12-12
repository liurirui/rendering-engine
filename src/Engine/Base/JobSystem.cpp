#include "JobSystem.h"
#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <list>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

NAMESPACE_START

struct JobSystem::State {
    struct Node {
        std::size_t remaining = 0;
        std::vector<std::size_t> children;
        // 零表示尚未就绪或已被领取。非零序号在所属队列内按先后顺序派发。
        std::uint64_t order = 0;
    };
    struct Run {
        JobGroup group;
        std::vector<Node> nodes;
        std::size_t running = 0;
        std::size_t finished = 0;
        std::exception_ptr error;
    };
    struct Work {
        std::shared_ptr<Run> run;
        std::size_t index = 0;
        std::uint64_t order = 0;
    };

    explicit State(std::size_t limit) : capacity(limit) {}

    std::size_t capacity;
    std::mutex mutex;
    std::condition_variable wake;
    std::list<std::shared_ptr<Run>> active;
    std::vector<std::thread> workers;
    std::uint64_t sequence = 0;
    unsigned int ioBurst = 0, cpuBurst = 0;
    bool stopping = false;

    // 组与组内任务均有上限，扫描就绪序号无需在工作线程中新建队列节点。
    Work claim(JobLane lane) {
        Work interactive, background;
        for (const auto& run : active) {
            auto& first = run->group.priority == JobPriority::Interactive ? interactive : background;
            for (std::size_t i = 0; i < run->nodes.size(); ++i) {
                const auto order = run->nodes[i].order;
                if (order && run->group.tasks[i].lane == lane && (!first.run || order < first.order))
                    first = {run, i, order};
            }
        }
        auto& burst = lane == JobLane::IO ? ioBurst : cpuBurst;
        // 等待中的后台任务每四次派发至少获得一次机会。
        const bool preferHigh = interactive.run && (!background.run || burst < 3);
        auto result = preferHigh ? interactive : background;
        if (result.run) {
            burst = preferHigh && background.run ? burst + 1 : 0;
            result.run->nodes[result.index].order = 0;
            ++result.run->running;
        }
        return result;
    }

    static void notify(const Run& run) noexcept {
        if (!run.group.completed) return;
        try {
            run.group.completed(run.group.context, run.error);
        } catch (...) {
            std::fputs("Job completion callback failed.\n", stderr);
        }
    }

    void perform(const Work& work) {
        auto& run = *work.run;
        std::exception_ptr failure;
        try {
            if (!run.group.context.cancellation.cancelled())
                run.group.tasks[work.index].execute(run.group.context);
        } catch (...) {
            failure = std::current_exception();
        }
        bool done = false;
        {
            std::lock_guard lock(mutex);
            --run.running;
            ++run.finished;
            if (failure && !run.error) run.error = failure;
            if (run.error || run.group.context.cancellation.cancelled()) {
                for (auto& node : run.nodes) node.order = 0;
                done = !run.running;
            } else {
                for (auto index : run.nodes[work.index].children) {
                    auto& child = run.nodes[index];
                    if (--child.remaining == 0) child.order = ++sequence;
                }
                done = run.finished == run.nodes.size();
            }
            if (done) active.remove(work.run);
        }
        wake.notify_all();
        if (done) notify(run);
    }

    void worker(JobLane lane) {
        for (;;) {
            Work work;
            {
                std::unique_lock lock(mutex);
                while (!stopping && !(work = claim(lane)).run) wake.wait(lock);
                if (stopping) return;
            }
            perform(work);
        }
    }
};

JobSystem::JobSystem(JobSystemOptions options) : state_(std::make_unique<State>(options.capacity)) {
    if (!options.capacity || ((options.ioThreads == 0) != (options.cpuThreads == 0)))
        throw std::invalid_argument("Invalid job capacity or worker configuration");
    if (!options.ioThreads) return;
    // 已知硬件并发度时尽量为主线程留出一个执行位置，两种职责至少各有一个线程。
    const auto cores = std::thread::hardware_concurrency();
    const std::size_t limit = cores > 2 ? cores - 1 : 2;
    const auto io = std::min(options.ioThreads, limit - 1);
    const auto cpu = std::min(options.cpuThreads, limit - io);
    try {
        for (std::size_t i = 0; i < io + cpu; ++i) {
            const auto lane = i < io ? JobLane::IO : JobLane::CPU;
            state_->workers.emplace_back([this, lane] { state_->worker(lane); });
        }
    } catch (...) {
        shutdown();
        throw;
    }
}

JobSystem::~JobSystem() { shutdown(); }

bool JobSystem::submit(JobGroup group) {
    if (group.tasks.empty() || group.tasks.size() > 64) return false;
    auto run = std::make_shared<State::Run>();
    run->group = std::move(group);
    run->nodes.resize(run->group.tasks.size());
    for (std::size_t i = 0; i < run->nodes.size(); ++i) {
        const auto& task = run->group.tasks[i];
        if (!task.execute || task.dependencies.size() > i) return false;
        std::uint64_t seen = 0;
        for (const auto parent : task.dependencies) {
            if (parent >= i || (seen & (1ull << parent))) return false;
            seen |= 1ull << parent;
            run->nodes[parent].children.push_back(i);
        }
        run->nodes[i].remaining = task.dependencies.size();
    }
    auto& state = *state_;
    {
        std::lock_guard lock(state.mutex);
        if (state.stopping || state.active.size() >= state.capacity) return false;
        state.active.push_back(run);
        for (auto& node : run->nodes)
            if (!node.remaining) node.order = ++state.sequence;
    }
    state.wake.notify_all();
    return true;
}

bool JobSystem::runOne(JobLane lane) {
    auto& state = *state_;
    State::Work work;
    {
        std::lock_guard lock(state.mutex);
        if (state.stopping || !state.workers.empty()) return false;
        work = state.claim(lane);
    }
    if (!work.run) return false;
    state.perform(work);
    return true;
}

bool JobSystem::shutdown() {
    auto& state = *state_;
    {
        std::lock_guard lock(state.mutex);
        if (state.stopping) return true;
        // 改变状态前拒绝自等待，避免留下无法再次关闭的可连接线程。
        for (const auto& worker : state.workers)
            if (worker.get_id() == std::this_thread::get_id()) return false;
        state.stopping = true;
        for (const auto& run : state.active) run->group.context.cancellation.cancel();
    }
    state.wake.notify_all();
    for (auto& worker : state.workers) worker.join();
    // 手动推进时任务可重入关闭。仍在执行的组由最外层 perform 返回时通知。
    std::list<std::shared_ptr<State::Run>> abandoned;
    {
        std::lock_guard lock(state.mutex);
        for (auto it = state.active.begin(); it != state.active.end();) {
            auto current = it++;
            if (!(*current)->running) abandoned.splice(abandoned.end(), state.active, current);
        }
    }
    for (const auto& run : abandoned) State::notify(*run);
    return true;
}

NAMESPACE_END
