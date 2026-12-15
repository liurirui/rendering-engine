#include "AssetManager.h"
#include "AssetMemory.h"
#include "ModelImporter.h"
#include <RHI/RenderContext.h>
#include <stdexcept>
#include <utility>

NAMESPACE_START

bool TextureVariant::valid() const {
    const auto filter = [](TexelFilter f) { return f == TexelFilter::Nearest || f == TexelFilter::Linear; };
    const auto wrap = [](SamplerAddressMode mode) {
        return mode == SamplerAddressMode::Repeat || mode == SamplerAddressMode::MirroredRepeat ||
            mode == SamplerAddressMode::ClampToEdge;
    };
    return !source.path.empty() && source.path.find(char(0)) == std::string::npos &&
        source.embedded.find(char(0)) == std::string::npos && filter(sampler.minFilter) && filter(sampler.magFilter) &&
        wrap(sampler.addressMode) && wrap(sampler.wrapV()) &&
        (sampler.mipmapMode == MipmapMode::None || sampler.mipmapMode == MipmapMode::Nearest ||
            sampler.mipmapMode == MipmapMode::Linear);
}

namespace {
// 只有这份 CPU 数据可被后台任务持有。取消后任务可晚于交付退出，不能携带设备引用。
struct ImageWork {
    TextureVariant variant;
    EncodedImage bytes;
    ImagePixels<unsigned char> pixels;
    CancellationToken cancellation;
    std::exception_ptr error;
    std::atomic<bool> complete{false};

    void read() {
        const auto& source = variant.source;
        bytes = source.embedded.empty() ? readImageBytes(source.path) : readModelSnapshot(source.path);
    }
    void decode() {
        const auto& source = variant.source;
        if (!source.embedded.empty())
            bytes = extractEmbeddedImage(source.path, source.embedded, std::move(bytes));
        if (!fitsImageDecoder(bytes.size()))
            throw std::runtime_error("Missing or oversized texture");
        const auto digest = contentDigest(bytes);
        if (variant.source.digest && digest != *variant.source.digest)
            throw std::runtime_error("Texture source changed");
        variant.source.digest = digest;
        pixels = decodeImage(bytes.data(), static_cast<int>(bytes.size()));
        EncodedImage{}.swap(bytes);
        if (!pixels.pixels) throw std::runtime_error("Texture decode failed: " + pixels.error);
    }
};
}

struct ModelLoadQueue::ImageJob {
    std::uint64_t revision;
    std::shared_ptr<ImageWork> work = std::make_shared<ImageWork>();
    std::unique_ptr<TextureUpload> transfer;
    std::exception_ptr failure;
};

void ModelLoadQueue::collectImageMemory(AssetMemorySurvey& survey) const {
    if (!image_) return;
    const auto& work = *image_->work;
    if (work.complete.load(std::memory_order_acquire)) {
        survey.addEncoded(&work.bytes);
        survey.addPixels(work.pixels.pixels.get(), work.pixels.width, work.pixels.height);
    } else survey.skipWorker();
    if (image_->transfer) survey.addStaging(image_->transfer->stagingBytes());
}

std::optional<std::uint64_t> ModelLoadQueue::requestTexture(TextureVariant variant) {
    if (closed_ || submitting_ || image_ || !variant.valid()) return {};
    variant.source.path = assets_.resolvePath(variant.source.path);
    auto candidate = std::make_shared<ImageJob>();
    candidate->revision = ++assets_.nextRevision_;
    const auto work = candidate->work;
    work->variant = std::move(variant);
    JobGroup group;
    group.context = {generation_, work->cancellation};
    group.priority = JobPriority::Interactive;
    group.tasks = {
        {JobLane::IO, {}, [work](const auto&) { work->read(); }},
        {JobLane::CPU, {0}, [work](const auto&) { work->decode(); }}
    };
    group.completed = [work](const JobContext&, std::exception_ptr error) {
        work->error = error;
        work->complete.store(true, std::memory_order_release);
    };
    if (!submitJobs(std::move(group))) return {};
    image_ = std::move(candidate);
    return image_->revision;
}

void ModelLoadQueue::cancelPendingImage() {
    if (image_) image_->work->cancellation.cancel();
}

bool ModelLoadQueue::cancelTexture(std::uint64_t ticket) {
    if (!image_ || image_->revision != ticket || image_->work->cancellation.cancelled()) return false;
    cancelPendingImage();
    return true;
}

std::optional<TextureCompletion> ModelLoadQueue::pollTexture() {
    if (!image_ || submitting_ || polling_) return {};
    struct Guard {
        bool& value;
        ~Guard() { value = false; }
    } guard{polling_};
    polling_ = true;
    auto& job = *image_;
    auto& work = *job.work;
    const auto cancelled = [&] { return closed_ || work.cancellation.cancelled(); };
    TextureCompletion event{job.revision, ModelStatus::Failed, {}, {}};
    try {
        std::shared_ptr<Texture2D> texture;
        if (!cancelled() && !job.transfer) {
            if (!work.complete.load(std::memory_order_acquire)) return {};
            if (work.error) std::rethrow_exception(work.error);
            texture = assets_.matchingTexture(work.variant);
            if (!texture) job.transfer = assets_.submitImage(work.variant, work.pixels);
            work.pixels = {};
        }
        if (job.transfer && !closed_) {
            if (!job.transfer->ready()) return {};
            if (!cancelled() && !job.failure) texture = job.transfer->take();
        }
        if (!cancelled() && texture) {
            event.texture = assets_.publishImage(work.variant, job.revision, std::move(texture));
            if (event.texture) event.status = ModelStatus::Ready;
        }
    } catch (...) {
        // 围栏查询失败不意味着上传结束。后续轮询只负责退休，不领取或发布失败的纹理。
        if (!job.failure) job.failure = std::current_exception();
        if (job.transfer && !closed_ && !job.transfer->deviceLost()) return {};
    }
    if (cancelled()) event.status = ModelStatus::Cancelled;
    event.error = job.failure;
    image_.reset();
    return event;
}

NAMESPACE_END
