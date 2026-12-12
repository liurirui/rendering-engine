#pragma once

#include "Constants.h"
#include <atomic>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <vector>

NAMESPACE_START

enum class JobLane { IO, CPU };
enum class JobPriority { Background, Interactive };

class CancellationToken {
public:
    void cancel() const noexcept { cancelled_->store(true); }
    bool cancelled() const noexcept { return cancelled_->load(); }
private:
    std::shared_ptr<std::atomic<bool>> cancelled_ = std::make_shared<std::atomic<bool>>(false);
};

struct JobContext {
    std::uint64_t projectGeneration = 0;
    CancellationToken cancellation;
};

struct JobTask {
    JobLane lane;
    // 只引用本组中排在当前任务前的下标，依赖全部成功后才可运行。
    std::vector<std::size_t> dependencies;
    std::function<void(const JobContext&)> execute;
};

struct JobGroup {
    JobContext context;
    JobPriority priority = JobPriority::Background;
    std::vector<JobTask> tasks;
    // 每个受理组只通知一次，回调运行在线程池或关闭调用线程，不能在回调内销毁线程池。
    std::function<void(const JobContext&, std::exception_ptr)> completed;
};

struct JobSystemOptions {
    // 容量按整组计，包括在运行及等待依赖的任务。每组至多 64 项。
    std::size_t capacity = 8;
    std::size_t ioThreads = 1;
    std::size_t cpuThreads = 2;
};

// submit 可并发。关闭与销毁由所有者串行执行，关闭过程中拒绝新请求。
// 两类线程都设为零时仅由所有者调用 runOne 推进，供可重放调度与测试使用。
class JobSystem {
public:
    explicit JobSystem(JobSystemOptions options = {});
    ~JobSystem();
    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;
    bool submit(JobGroup group);
    bool runOne(JobLane lane);
    // 本池工作线程不能等待自己退出，拒绝时返回假且不改变运行状态。
    bool shutdown();

private:
    struct State;
    std::unique_ptr<State> state_;
};

NAMESPACE_END
