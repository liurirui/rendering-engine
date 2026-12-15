#pragma once

#include "AssetIdentity.h"
#include "TextureSource.h"
#include <Base/JobSystem.h>
#include <exception>
#include <functional>
#include <list>
#include <memory>
#include <optional>

NAMESPACE_START

class AssetManager;
class AssetMemorySurvey;
struct ModelAsset;
struct ModelCompletion;

class ModelExecutor {
public:
    virtual ~ModelExecutor() = default;
    // 受理后按依赖运行并完成一次，拒绝时不保留任务。关闭返回前须停止并释放全部任务。
    virtual bool submit(JobGroup group) = 0;
    virtual void shutdown() = 0;
};

// 生产执行器必须具备两种线程，手动调度通过测试执行器注入。
std::unique_ptr<ModelExecutor> makeModelExecutor(JobSystemOptions options);

enum class ModelReason { None, UserCancelled, Superseded, ProjectClosed, ImportFailed, UploadFailed, DeviceLost, PayloadLimit };

// 每张票据单独订阅一次。仅由设备线程查询，终态不持有资源或场景。
struct ModelRequest {
    std::uint64_t projectGeneration = 0;
    std::uint64_t assetRevision = 0;
    std::uint64_t consumerId = 0;
    std::uint64_t subscriptionId = 0;
    ModelPhase phase() const;
    ModelReason reason() const;
    bool retryable() const;
    std::size_t submittedBytes() const;
    // 可在交付前登记一次。设备线程在轮询或关闭排空时调用，捕获对象须活到交付。
    // 回调可以提交和取消请求，不得销毁队列、管理器或递归轮询。
    bool onCompletion(std::function<void(const ModelCompletion&)> callback) const;

private:
    friend class ModelLoadQueue;
    struct Progress;
    std::shared_ptr<Progress> progress_;
};

// 普通载入重读依赖后可复用同版本，显式重导始终创建新几何。
enum class ModelLoadMode { ReuseMatching, Reimport };

enum class ModelStatus { Ready, Failed, Cancelled };

struct ModelCompletion {
    ModelRequest request;
    ModelStatus status;
    std::shared_ptr<ModelAsset> model;
    // 解析或设备操作抛出异常时保留原始诊断。
    std::exception_ptr error;
};

struct TextureCompletion {
    std::uint64_t ticket;
    ModelStatus status;
    std::shared_ptr<Texture2D> texture;
    std::exception_ptr error;
};

// 每个项目一份。限制待交付的 CPU 有效载荷、模型纹理在途暂存和已发布模型缓存。
// 解析器临时内存与场景仍在使用的资源不受硬性限制。
struct ModelMemoryLimits {
    std::size_t decoded = 512ull << 20;
    std::size_t staging = 64ull << 20;
    std::size_t cache = 768ull << 20;
};

struct UploadBudget {
    std::size_t bytes = 8 * 1024 * 1024;
    double milliseconds = 2.0;
};

struct UploadFrame {
    std::uint64_t frame = 0;
    std::size_t submittedBytes = 0;
    std::size_t submittedCount = 0;
    std::size_t oversized = 0;
    std::size_t slowUploads = 0;
    double elapsedMilliseconds = 0;
    std::size_t queueDepth = 0;
    std::size_t inFlightBytes = 0;
    std::size_t retiredBytes = 0;
    std::size_t payloadBytes = 0;
    std::size_t peakPayloadBytes = 0;
    std::size_t peakStagingBytes = 0;
    std::size_t peakFrameBytes = 0;
    std::size_t payloadRejections = 0;
    std::size_t stagingDeferrals = 0;
    std::size_t oversizedTotal = 0;
    std::size_t cacheBytes = 0;
    std::size_t reclaimedBytes = 0;
};

// 设备线程独占。每个项目使用独立的 AssetManager，队列须先于它关闭并析构。
// 相同路径、身份和导入选项的普通请求共享一轮读取。显式重导抢占同身份较早版本。
class ModelLoadQueue {
public:
    explicit ModelLoadQueue(AssetManager& assets, std::uint64_t generation,
        std::size_t capacity = 8, std::unique_ptr<ModelExecutor> executor = {}, ModelMemoryLimits limits = {});
    ~ModelLoadQueue();
    ModelLoadQueue(const ModelLoadQueue&) = delete;
    ModelLoadQueue& operator=(const ModelLoadQueue&) = delete;

    // 执行器提交期间拒绝重入请求，延迟关闭执行器至提交返回。
    // 容量按未交付完毕的作业计，每组最多 64 个订阅。拒绝不产生事件，也不撤销旧版本。
    std::optional<ModelRequest> request(ModelSource source, std::uint64_t consumerId,
        ModelLoadMode mode = ModelLoadMode::Reimport, JobPriority priority = JobPriority::Interactive);
    bool cancel(ModelRequest request);
    // 交互式单图请求独占一个位置，共用执行器。与模型分别轮询，最多一笔单图上传在途。
    // 单图位置不预留线程池容量，执行器已满时拒绝，可稍后重试。
    // 必须取走上一次终态才可再次受理。取消后仍须轮询至回收，关闭时允许阻塞。
    std::optional<std::uint64_t> requestTexture(TextureVariant variant);
    bool cancelTexture(std::uint64_t ticket);
    std::optional<TextureCompletion> pollTexture();
    // 宿主按世代和消费者标识复核挂接目标。调用期间禁止递归轮询。
    // 每帧调用一次。零预算只回收和处理终态，单个超大资源独占一次提交机会。
    std::optional<ModelCompletion> poll(UploadBudget budget = {});
    // 设备线程已接收的成功解码产物数量，每个作业只计一次，不按订阅重复累计。
    std::size_t decodedModels() const { return decodedModels_; }
    void collectMemory(AssetMemorySurvey& survey) const;
    const UploadFrame& lastFrame() const { return lastFrame_; }
    const ModelMemoryLimits& limits() const { return limits_; }
    // 停止接收、撤销未交付请求并等待后台退出。仍可轮询取走取消事件。
    void close();
    // 尚未领取终态的订阅数。
    std::size_t pending() const;

private:
    void collectImageMemory(AssetMemorySurvey& survey) const;
    struct ImageJob;
    std::shared_ptr<ImageJob> image_;
    bool submitJobs(JobGroup group);
    void cancelPendingImage();
    struct Job;
    ModelRequest subscribe(Job& job, std::uint64_t consumerId);
    void invalidate(Job& job);
    std::optional<ModelCompletion> takeCompletion();
    std::uint64_t nextSubscription_ = 0;
    std::size_t decodedModels_ = 0;
    AssetManager& assets_;
    std::uint64_t generation_;
    const std::size_t capacity_;
    ModelMemoryLimits limits_;
    struct PayloadPool;
    std::shared_ptr<PayloadPool> payloads_;
    std::unique_ptr<ModelExecutor> executor_;
    std::list<Job> jobs_;
    UploadFrame lastFrame_;
    bool submitting_ = false;
    bool closed_ = false;
    bool polling_ = false;
};

NAMESPACE_END
