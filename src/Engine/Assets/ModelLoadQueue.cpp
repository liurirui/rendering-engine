#include "ModelLoadQueue.h"
#include "AssetManager.h"
#include "ModelImporter.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

NAMESPACE_START
namespace {

class ImportWorker final : public ModelExecutor {
public:
    explicit ImportWorker(std::size_t capacity) : capacity_(capacity), worker_([this] { run(); }) {}
    ~ImportWorker() override { shutdown(); }

    bool submit(std::function<void()> work) override {
        {
            std::lock_guard lock(mutex_);
            if (stopping_ || tasks_.size() >= capacity_) return false;
            tasks_.push_back(std::move(work));
        }
        wake_.notify_one();
        return true;
    }

    void shutdown() override {
        if (!worker_.joinable()) return;
        std::deque<std::function<void()>> abandoned;
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
            abandoned.swap(tasks_);
        }
        wake_.notify_one();
        worker_.join();
    }

private:
    void run() {
        for (;;) {
            std::function<void()> work;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [&] { return stopping_ || !tasks_.empty(); });
                if (stopping_) return;
                work = std::move(tasks_.front());
                tasks_.pop_front();
            }
            work();
        }
    }

    const std::size_t capacity_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::function<void()>> tasks_;
    bool stopping_ = false;
    std::thread worker_;
};

struct ImportResult {
    std::atomic<bool> cancelled{false};
    std::atomic<bool> complete{false};
    std::unique_ptr<ModelImport> imported;
    std::exception_ptr error;
};
}

struct ModelLoadQueue::Job {
    ModelRequest request;
    std::string key;
    std::shared_ptr<ImportResult> result;
};

ModelLoadQueue::ModelLoadQueue(AssetManager& assets, std::uint64_t generation,
    std::size_t capacity, std::unique_ptr<ModelExecutor> executor)
    : assets_(assets), generation_(generation), capacity_(capacity),
      executor_(executor ? std::move(executor) : std::make_unique<ImportWorker>(capacity)) {}

ModelLoadQueue::~ModelLoadQueue() { close(); }

std::size_t ModelLoadQueue::pending() const { return jobs_.size(); }

std::optional<ModelRequest> ModelLoadQueue::request(ModelSource source, std::uint64_t consumerId) {
    if (closed_ || submitting_ || source.path.empty() || pending() >= capacity_) return {};
    source.path = assets_.resolvePath(source.path);
    auto result = std::make_shared<ImportResult>();
    const ModelRequest id{generation_, ++assets_.nextRevision_, consumerId};
    // 紧邻的下一号只用于撤销本请求。即使提交期间重入撤销旧请求，也不会越过更新的候选。
    ++assets_.nextRevision_;
    const auto key = source.key();
    auto& revision = assets_.revisions_[key];
    // 提交完成前不进入可轮询列表。提前分配节点，受理后只转移所有权。
    std::list<Job> candidate{{id, key, result}};
    submitting_ = true;
    bool accepted = false;
    try {
        accepted = executor_->submit([source = std::move(source), result] {
            if (result->cancelled.load()) return;
            try {
                result->imported = importModelAsset(source);
            } catch (...) {
                result->error = std::current_exception();
            }
            // 发布后工作线程不再访问产物。设备线程取得独占所有权才开始上传。
            result->complete.store(true, std::memory_order_release);
        });
    } catch (...) {
        submitting_ = false;
        if (closed_) executor_->shutdown();
        throw;
    }
    submitting_ = false;
    if (closed_) {
        result->cancelled = true;
        executor_->shutdown();
        return {};
    }
    if (!accepted) return {};
    // 提交期间同步重导入也可能已领取更新的修订号。
    if (revision < id.assetRevision) revision = id.assetRevision;
    jobs_.splice(jobs_.end(), candidate);
    return id;
}

bool ModelLoadQueue::cancel(ModelRequest id) {
    for (auto& job : jobs_) {
        if (job.request.projectGeneration != id.projectGeneration ||
            job.request.consumerId != id.consumerId || job.request.assetRevision != id.assetRevision) continue;
        if (job.result->cancelled.exchange(true)) return false;
        auto& revision = assets_.revisions_.at(job.key);
        if (revision == id.assetRevision) revision = id.assetRevision + 1;
        return true;
    }
    return false;
}

std::optional<ModelCompletion> ModelLoadQueue::poll() {
    if (polling_) return {};
    for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
        const auto id = it->request;
        auto& result = *it->result;
        const auto current = [&] {
            return id.projectGeneration == generation_ && assets_.revisions_.at(it->key) == id.assetRevision;
        };
        if (current() && !result.complete.load(std::memory_order_acquire)) continue;
        ModelCompletion event{id, ModelStatus::Cancelled, {}, {}};
        if (current()) {
            event.error = result.error;
            polling_ = true;
            try {
                if (result.imported) event.model = assets_.uploadModel(std::move(*result.imported), id.assetRevision);
            } catch (...) {
                event.error = std::current_exception();
            }
            polling_ = false;
            if (event.model) event.status = ModelStatus::Ready;
            else if (current()) event.status = ModelStatus::Failed;
        } else result.cancelled = true;
        jobs_.erase(it);
        return event;
    }
    return {};
}

void ModelLoadQueue::close() {
    if (closed_) return;
    closed_ = true;
    ++generation_;
    for (const auto& job : jobs_) cancel(job.request);
    if (!submitting_) executor_->shutdown();
}

NAMESPACE_END
