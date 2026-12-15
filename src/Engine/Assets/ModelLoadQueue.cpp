#include "ModelLoadQueue.h"
#include "AssetMemory.h"
#include "AssetManager.h"
#include "ModelUpload.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <stdexcept>
#include <utility>

NAMESPACE_START
namespace {
class ModelPool final : public ModelExecutor {
public:
    explicit ModelPool(JobSystemOptions options) : jobs_(options) {}
    bool submit(JobGroup group) override { return jobs_.submit(std::move(group)); }
    void shutdown() override { jobs_.shutdown(); }
private:
    JobSystem jobs_;
};
}

std::unique_ptr<ModelExecutor> makeModelExecutor(JobSystemOptions options) {
    if (!options.ioThreads || !options.cpuThreads)
        throw std::invalid_argument("Model executor requires I/O and CPU workers");
    return std::make_unique<ModelPool>(options);
}

struct ModelRequest::Progress {
    std::weak_ptr<ModelImportResult> result;
    std::optional<ModelPhase> overridePhase;
    ModelReason reason = ModelReason::None;
    std::size_t submittedBytes = 0;
    std::function<void(const ModelCompletion&)> callback;
};

ModelPhase ModelRequest::phase() const {
    if (progress_) {
        if (progress_->overridePhase) return *progress_->overridePhase;
        if (const auto result = progress_->result.lock()) return result->phase.load();
    }
    return ModelPhase::Cancelled;
}

ModelReason ModelRequest::reason() const {
    return progress_ ? progress_->reason : ModelReason::ProjectClosed;
}

bool ModelRequest::retryable() const {
    return phase() != ModelPhase::Cancelling && (reason() == ModelReason::UserCancelled ||
        reason() == ModelReason::ImportFailed || reason() == ModelReason::UploadFailed || reason() == ModelReason::PayloadLimit);
}

std::size_t ModelRequest::submittedBytes() const {
    return progress_ ? progress_->submittedBytes : 0;
}

bool ModelRequest::onCompletion(std::function<void(const ModelCompletion&)> callback) const {
    const auto stage = phase();
    if (!callback || !progress_ || progress_->callback || stage == ModelPhase::Ready ||
        stage == ModelPhase::Cancelled || stage == ModelPhase::Failed) return false;
    progress_->callback = std::move(callback);
    return true;
}

// CPU 工作线程只在交付边界尝试预留，绝不占住工作线程等待主线程回收。
// 额度跟随共享作业，不跟随订阅数。已取消作业也可能晚于队列条目退出。
struct ModelLoadQueue::PayloadPool {
    std::atomic<std::size_t> bytes{0}, peak{0};
    struct Lease {
        std::shared_ptr<PayloadPool> pool;
        std::size_t size = 0;
        bool rejected = false;
        explicit Lease(std::shared_ptr<PayloadPool> owner) : pool(std::move(owner)) {}
        ~Lease() { release(); }
        void release() {
            if (size) pool->bytes.fetch_sub(std::exchange(size, 0));
        }
        bool reserve(const ModelImport& data, std::size_t limit) {
            AssetMemorySurvey survey;
            survey.add(data.model.get());
            for (const auto& entry : data.images) {
                survey.addEncoded(&entry.second.embedded);
                const auto& image = entry.second.decoded;
                survey.addPixels(image.pixels.get(), image.width, image.height);
            }
            const auto needed = survey.stats().total();
            auto current = pool->bytes.load();
            do {
                if (current > limit || needed > limit - current) {
                    rejected = true;
                    return false;
                }
            } while (!pool->bytes.compare_exchange_weak(current, current + needed));
            size = needed;
            auto peak = pool->peak.load();
            while (peak < current + needed && !pool->peak.compare_exchange_weak(peak, current + needed)) {}
            return true;
        }
    };
};

struct ModelLoadQueue::Job {
    std::uint64_t revision;
    ModelLoadMode mode;
    std::string key;
    std::string path;
    std::shared_ptr<ModelImportResult> result;
    std::list<ModelRequest> subscribers;
    std::optional<AssetManager::Upload> upload;
    std::optional<ModelCompletion> outcome;
    ModelReason failure = ModelReason::None;
    std::shared_ptr<PayloadPool::Lease> payload;
};

void ModelLoadQueue::collectMemory(AssetMemorySurvey& survey) const {
    for (const auto& job : jobs_) {
        if (job.outcome) survey.add(job.outcome->model.get());
        // 订阅合并后每个作业只访问一次。取消并不代表后台已经停止写入。
        if (!job.result->complete.load(std::memory_order_acquire)) {
            survey.skipWorker();
            continue;
        }
        const auto* candidate = job.upload ? &job.upload->imported : job.result->imported.get();
        if (candidate) {
            survey.add(candidate->model.get());
            for (const auto& pair : candidate->images) {
                const auto& image = pair.second;
                survey.addEncoded(&image.embedded);
                survey.addPixels(image.decoded.pixels.get(), image.decoded.width, image.decoded.height);
            }
        }
        if (job.upload && job.upload->transfer) survey.addStaging(job.upload->transfer->stagingBytes());
    }
    collectImageMemory(survey);
}

ModelRequest ModelLoadQueue::subscribe(Job& job, std::uint64_t consumerId) {
    ModelRequest id;
    id.projectGeneration = generation_;
    id.assetRevision = job.revision;
    id.consumerId = consumerId;
    id.subscriptionId = ++nextSubscription_;
    id.progress_ = std::make_shared<ModelRequest::Progress>();
    id.progress_->result = job.result;
    if (!job.subscribers.empty()) id.progress_->submittedBytes = job.subscribers.front().submittedBytes();
    job.subscribers.push_back(id);
    return id;
}

ModelLoadQueue::ModelLoadQueue(AssetManager& assets, std::uint64_t generation,
    std::size_t capacity, std::unique_ptr<ModelExecutor> executor, ModelMemoryLimits limits)
    : assets_(assets), generation_(generation), capacity_(capacity), limits_(limits), payloads_(std::make_shared<PayloadPool>()),
      executor_(executor ? std::move(executor) : makeModelExecutor({capacity})) {}

ModelLoadQueue::~ModelLoadQueue() {
    close();
    pollTexture();
    while (poll()) {}
}

std::size_t ModelLoadQueue::pending() const {
    std::size_t count = 0;
    for (const auto& job : jobs_) count += job.subscribers.size();
    return count;
}

bool ModelLoadQueue::submitJobs(JobGroup group) {
    const auto cancellation = group.context.cancellation;
    submitting_ = true;
    bool accepted = false;
    try {
        accepted = executor_->submit(std::move(group));
    } catch (...) {
        submitting_ = false;
        if (closed_) executor_->shutdown();
        throw;
    }
    submitting_ = false;
    if (closed_) {
        cancellation.cancel();
        executor_->shutdown();
        return {};
    }
    return accepted;
}

std::optional<ModelRequest> ModelLoadQueue::request(ModelSource source, std::uint64_t consumerId,
    ModelLoadMode mode, JobPriority priority) {
    if (closed_ || submitting_ || source.path.empty()) return {};
    source.path = assets_.resolvePath(source.path);
    const auto key = source.key();
    if (mode == ModelLoadMode::ReuseMatching) {
        for (auto& job : jobs_) {
            if (job.mode != mode || job.key != key || job.path != source.path || job.outcome ||
                job.result->cancellation.cancelled() || assets_.revisions_.at(key) != job.revision) continue;
            if (job.subscribers.size() >= 64) return {};
            return subscribe(job, consumerId);
        }
    }
    if (jobs_.size() >= capacity_) return {};
    auto result = std::make_shared<ModelImportResult>();
    const auto assigned = ++assets_.nextRevision_;
    // 预留紧邻的下一号，仅用于本组最后一个订阅撤销。
    ++assets_.nextRevision_;
    auto& revision = assets_.revisions_[key];
    std::list<Job> candidate;
    candidate.push_back({assigned, mode, key, source.path, result});
    const auto id = subscribe(candidate.front(), consumerId);
    auto group = modelImportJobs(std::move(source), generation_, priority, result);
    auto lease = std::make_shared<PayloadPool::Lease>(payloads_);
    candidate.front().payload = lease;
    group.completed = [done = std::move(group.completed), result, lease, limit = limits_.decoded]
        (const JobContext& context, std::exception_ptr error) {
        try {
            if (result->imported && (result->cancellation.cancelled() || !lease->reserve(*result->imported, limit)))
                result->imported.reset();
        } catch (...) {
            result->imported.reset();
            error = std::current_exception();
        }
        done(context, error);
    };
    if (!submitJobs(std::move(group))) return {};
    // 提交期间同步重导入也可能已领取更新的修订号。
    if (revision < id.assetRevision) revision = id.assetRevision;
    jobs_.splice(jobs_.end(), candidate);
    return id;
}

void ModelLoadQueue::invalidate(Job& job) {
    job.result->cancellation.cancel();
    auto& revision = assets_.revisions_.at(job.key);
    if (revision == job.revision) revision = job.revision + 1;
}

bool ModelLoadQueue::cancel(ModelRequest id) {
    if (closed_ || !id.progress_) return false;
    for (auto& job : jobs_) {
        if (job.revision != id.assetRevision) continue;
        for (auto& sub : job.subscribers) {
            if (sub.progress_ != id.progress_ || sub.consumerId != id.consumerId ||
                sub.subscriptionId != id.subscriptionId || sub.projectGeneration != id.projectGeneration) continue;
            if (sub.phase() == ModelPhase::Cancelling) return false;
            sub.progress_->overridePhase = ModelPhase::Cancelling;
            sub.progress_->reason = ModelReason::UserCancelled;
            const bool last = std::all_of(job.subscribers.begin(), job.subscribers.end(),
                [](const auto& other) { return other.phase() == ModelPhase::Cancelling; });
            if (last) invalidate(job);
            return true;
        }
    }
    return false;
}

std::optional<ModelCompletion> ModelLoadQueue::poll(UploadBudget budget) {
    if (polling_ || submitting_) return {};
    polling_ = true;
    const auto start = std::chrono::steady_clock::now();
    UploadFrame stats{lastFrame_.frame + 1};
    stats.peakStagingBytes = lastFrame_.peakStagingBytes;
    stats.inFlightBytes = lastFrame_.inFlightBytes;
    stats.payloadRejections = lastFrame_.payloadRejections;
    stats.cacheBytes = lastFrame_.cacheBytes;
    stats.reclaimedBytes = lastFrame_.reclaimedBytes;
    // 推进与交付分开。取消消息不能挤掉设备轮询，回调内新增的作业留给下一帧。
    auto remaining = jobs_.size();
    for (auto it = jobs_.begin(); remaining > 0; ++it, --remaining) {
        if (it->outcome) continue;
        auto& result = *it->result;
        const auto current = [&] {
            return !closed_ && assets_.revisions_.at(it->key) == it->revision;
        };
        if (!current()) result.cancellation.cancel();
        if (current() && !result.complete.load(std::memory_order_acquire)) continue;
        // 每个作业只归集本轮自身的提交量。中途加入的订阅共享同一份累计进度。
        struct RecordBytes {
            Job& job;
            const UploadFrame& stats;
            std::size_t before;
            ~RecordBytes() {
                for (auto& sub : job.subscribers)
                    sub.progress_->submittedBytes += stats.submittedBytes - before;
            }
        } record{*it, stats, stats.submittedBytes};
        ModelCompletion completion{it->subscribers.front(), ModelStatus::Cancelled, {}, {}};
        try {
            // 即使撤销也须保留已提交的纹理和暂存，正常帧只查询围栏。
            if (it->upload && !it->upload->retire(assets_, stats, closed_)) continue;
            if (it->upload && it->upload->failure) completion.error = it->upload->failure;
            else if (current()) {
                completion.error = result.error;
                if (it->payload->rejected) {
                    it->failure = ModelReason::PayloadLimit;
                    ++stats.payloadRejections;
                }
                if (!it->upload && result.imported) {
                    ++decodedModels_;
                    if (it->mode == ModelLoadMode::ReuseMatching)
                        completion.model = assets_.reuseMatching(*result.imported, it->revision);
                    if (!completion.model)
                        it->upload.emplace(AssetManager::Upload{std::move(*result.imported), it->revision});
                }
                if (it->upload) {
                    if (!it->upload->advance(assets_, &stats, budget, start, limits_.staging)) {
                        result.phase = it->upload->transfer ? ModelPhase::InFlight : ModelPhase::WaitingForUpload;
                        continue;
                    }
                    completion.model = std::move(it->upload->published);
                }
            } else result.cancellation.cancel();
        } catch (...) {
            completion.error = std::current_exception();
            if (it->upload && it->upload->transfer) {
                // 查询失败不代表 GPU 已完成。保留首个异常，后续帧只查询退休，不再领取或发布。
                auto& upload = *it->upload;
                if (!upload.failure) upload.failure = completion.error;
                if (!upload.transfer->deviceLost() && !closed_) {
                    result.phase = ModelPhase::InFlight;
                    continue;
                }
                if (upload.transfer->deviceLost()) it->failure = ModelReason::DeviceLost;
                upload.retire(assets_, stats, true);
                completion.error = upload.failure;
            }
        }
        if (completion.model) completion.status = ModelStatus::Ready;
        else if (current()) {
            completion.status = ModelStatus::Failed;
            if (it->failure == ModelReason::None)
                it->failure = it->upload ? ModelReason::UploadFailed : ModelReason::ImportFailed;
        }
        it->outcome = completion;
        // 多位订阅者可能分帧领取，只保留结果。尚未退出的旧工作线程仍独占其解析数据。
        it->upload.reset();
        if (result.complete.load(std::memory_order_acquire)) {
            result.imported.reset();
            it->payload->release();
        }
        for (auto& sub : it->subscribers)
            if (!sub.progress_->overridePhase) sub.progress_->overridePhase = ModelPhase::AwaitingDelivery;
    }
    auto event = takeCompletion();
    if (event) {
        auto callback = std::exchange(event->request.progress_->callback, {});
        if (callback) {
            try {
                callback(*event);
            } catch (...) {
                std::fputs("Model subscription callback failed.\n", stderr);
            }
        }
    }
    stats.queueDepth = pending();
    stats.payloadBytes = payloads_->bytes.load();
    stats.peakPayloadBytes = payloads_->peak.load();
    stats.peakFrameBytes = (std::max)(lastFrame_.peakFrameBytes, stats.submittedBytes);
    stats.oversizedTotal = lastFrame_.oversizedTotal + stats.oversized;
    if (event && event->status == ModelStatus::Ready) {
        // 交付后才检查软预算。外部引用持续有效，压力无法解除时向面板如实报告。
        try {
            stats.cacheBytes = assets_.importCacheBytes();
            if (stats.cacheBytes > limits_.cache) {
                assets_.releaseUnusedModels();
                const auto after = assets_.importCacheBytes();
                stats.reclaimedBytes += stats.cacheBytes - (std::min)(stats.cacheBytes, after);
                stats.cacheBytes = after;
            }
        } catch (const std::bad_alloc&) {
            std::fputs("Could not sample import cache memory.\n", stderr);
        }
    }
    stats.elapsedMilliseconds = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    lastFrame_ = stats;
    polling_ = false;
    return event;
}

std::optional<ModelCompletion> ModelLoadQueue::takeCompletion() {
    for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
        auto& subscribers = it->subscribers;
        if (!it->outcome) {
            if (subscribers.size() == 1) continue;
            const auto cancelled = std::find_if(subscribers.begin(), subscribers.end(),
                [](const auto& sub) { return sub.phase() == ModelPhase::Cancelling; });
            if (cancelled == subscribers.end()) continue;
            cancelled->progress_->overridePhase = ModelPhase::Cancelled;
            ModelCompletion event{*cancelled, ModelStatus::Cancelled, {}, {}};
            subscribers.erase(cancelled);
            // 单组持续产生取消事件时，其他组也要有机会交付已经确定的结果。
            jobs_.splice(jobs_.end(), jobs_, it);
            return event;
        }
        // 已确定的共享结果不受后续重导影响。仅项目关闭或订阅者自己撤销可阻止交付。
        auto event = *it->outcome;
        event.request = subscribers.front();
        if (closed_ || event.request.phase() == ModelPhase::Cancelling) {
            event.status = ModelStatus::Cancelled;
            event.model.reset();
        }
        auto& progress = *event.request.progress_;
        if (event.status == ModelStatus::Ready) progress.overridePhase = ModelPhase::Ready;
        else if (event.status == ModelStatus::Failed) {
            progress.overridePhase = ModelPhase::Failed;
            progress.reason = it->failure;
        } else {
            progress.overridePhase = ModelPhase::Cancelled;
            if (progress.reason == ModelReason::None)
                progress.reason = closed_ ? ModelReason::ProjectClosed : ModelReason::Superseded;
        }
        subscribers.pop_front();
        if (subscribers.empty()) jobs_.erase(it);
        else jobs_.splice(jobs_.end(), jobs_, it);
        return event;
    }
    return {};
}

void ModelLoadQueue::close() {
    if (closed_) return;
    closed_ = true;
    ++generation_;
    cancelPendingImage();
    for (auto& job : jobs_) {
        invalidate(job);
        for (auto& sub : job.subscribers) {
            sub.progress_->overridePhase = ModelPhase::Cancelling;
            sub.progress_->reason = ModelReason::ProjectClosed;
        }
    }
    if (!submitting_) executor_->shutdown();
}

NAMESPACE_END
