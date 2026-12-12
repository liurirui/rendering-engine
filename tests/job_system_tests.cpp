#include <Base/JobSystem.h>
#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace realtimerenderingengine;

namespace {
void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

JobGroup single(JobPriority priority, std::function<void(const JobContext&)> task) {
    JobGroup group;
    group.priority = priority;
    group.tasks.push_back({JobLane::CPU, {}, std::move(task)});
    return group;
}

void dependencies() {
    JobGroup graph;
    graph.context.projectGeneration = 7;
    std::string order;
    graph.tasks = {
        {JobLane::IO, {}, [&](const auto&) { order += 'a'; }},
        {JobLane::CPU, {}, [&](const auto&) { order += 'b'; }},
        {JobLane::CPU, {0, 1}, [&](const auto&) { order += 'c'; }}
    };
    bool reentered = false;
    JobSystem pool({1, 0, 0});
    graph.completed = [&](const JobContext& context, std::exception_ptr error) {
        if (context.projectGeneration == 7 && !error)
            reentered = pool.submit(single(JobPriority::Background, [&](const auto&) { order += 'd'; }));
    };
    auto invalid = graph;
    invalid.tasks[2].dependencies = {1, 1};
    require(!pool.submit(invalid), "duplicate dependency accepted");
    invalid.tasks[2].dependencies = {2};
    require(!pool.submit(invalid), "cycle accepted");
    require(pool.submit(graph) && !pool.submit(graph), "capacity not enforced");
    require(pool.runOne(JobLane::CPU) && !pool.runOne(JobLane::CPU) && order == "b",
        "dependent ran before both parents");
    require(pool.runOne(JobLane::IO) && pool.runOne(JobLane::CPU) && reentered &&
        pool.runOne(JobLane::CPU) && order == "bacd", "dependency or completion reentry failed");
}

void fairness() {
    std::string order;
    JobSystem pool({9, 0, 0});
    for (int i = 0; i < 9; ++i) {
        const auto priority = i < 2 ? JobPriority::Background : JobPriority::Interactive;
        require(pool.submit(single(priority, [&, i](const auto&) { order += char('0' + i); })), "submit failed");
    }
    while (pool.runOne(JobLane::CPU)) {}
    require(order == "234056718", "background starvation or FIFO violation");
}

void terminals() {
    int calls = 0, notifications = 0;
    JobSystem pool({1, 0, 0});
    auto group = single(JobPriority::Interactive, [&](const auto&) {
        ++calls;
        throw std::runtime_error("injected");
    });
    group.tasks.push_back({JobLane::IO, {0}, [&](const auto&) { ++calls; }});
    group.completed = [&](const JobContext& context, std::exception_ptr error) {
        if (error || context.cancellation.cancelled()) ++notifications;
    };
    require(pool.submit(group) && pool.runOne(JobLane::CPU) && !pool.runOne(JobLane::IO) &&
        calls == 1 && notifications == 1, "failed group continued");
    require(pool.submit(group), "cancel submit failed");
    group.context.cancellation.cancel();
    require(pool.runOne(JobLane::CPU) && calls == 1 && notifications == 2, "cancelled group executed");
    group.context.cancellation = {};
    group.tasks.front().execute = [&](const auto&) { pool.shutdown(); };
    require(pool.submit(group) && pool.runOne(JobLane::CPU) && notifications == 3 &&
        !pool.submit(group), "shutdown delivered multiple outcomes");
}

void threaded() {
    using namespace std::chrono_literals;
    std::promise<void> ioStarted;
    auto ioGate = ioStarted.get_future().share();
    std::promise<void> started;
    auto gate = started.get_future().share();
    std::promise<bool> completed;
    auto result = completed.get_future();
    std::thread::id io, cpu;
    bool concurrent = false;
    bool rejectedTaskShutdown = false;
    JobSystem pool({1, 1, 2});
    JobGroup group;
    group.tasks = {
        {JobLane::IO, {}, [&](const auto&) {
            io = std::this_thread::get_id();
            ioStarted.set_value();
            concurrent = gate.wait_for(5s) == std::future_status::ready;
        }},
        {JobLane::CPU, {}, [&](const auto&) {
            cpu = std::this_thread::get_id();
            rejectedTaskShutdown = !pool.shutdown();
            started.set_value();
            require(ioGate.wait_for(5s) == std::future_status::ready, "I/O worker did not overlap");
        }},
        {JobLane::CPU, {0, 1}, [&](const auto&) { require(io != cpu && concurrent, "lanes not independent"); }}
    };
    group.completed = [&](const auto&, std::exception_ptr error) {
        const bool rejectedCallbackShutdown = !pool.shutdown();
        completed.set_value(!error && rejectedTaskShutdown && rejectedCallbackShutdown);
    };
    require(pool.submit(std::move(group)) && result.wait_for(10s) == std::future_status::ready && result.get(),
        "threaded join failed");
    require(pool.shutdown(), "owner shutdown rejected");
}
}

int main() {
    try {
        dependencies();
        fairness();
        terminals();
        threaded();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
