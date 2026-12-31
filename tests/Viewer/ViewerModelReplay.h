#pragma once

#include "ViewerReplayDriver.h"
#include "ViewerSession.h"
#include "ViewerWindowPresentation.h"
#include <Engine/Scene/Mesh.h>
#include <stdexcept>

namespace realtimerenderingengine {

// 回放走普通导入、取消和重试入口。只观察自己的票据，不能替正式会话轮询队列。
class ViewerModelReplay final : public ViewerReplayDriver {
public:
    static constexpr const char* fixture = "tests/fixtures/packed.gltf";
    explicit ViewerModelReplay(ModelReplay mode) : closeDuringUpload_(mode != ModelReplay::CancelAndRetry) {}

    double frameTime(ViewerSession&) override { return glfwGetTime(); }

    void beforeImports(ViewerSession& session) override {
        if (request_) return;
        request_ = session.modelImport().activeRequest();
        if (!request_) throw std::runtime_error("Viewer model replay: initial request rejected.");
    }

    bool afterPresent(const ReplayPresentation& frame) override {
        auto& loader = frame.session.modelImport();
        if (++frames_ > 240) throw std::runtime_error("Viewer model replay timed out.");
        if (closeDuringUpload_) return frame.displayed && request_->submittedBytes() && loader.busy();

        if (frame.displayed && loader.busy()) {
            previousVisible_ = frame.visibleItems;
            ++previousFrames_;
        }
        if (!retried_) {
            if (loader.busy()) {
                if (request_->submittedBytes() && request_->phase() != ModelPhase::Cancelling) loader.cancel();
            } else {
                if (request_->phase() != ModelPhase::Cancelled || request_->reason() != ModelReason::UserCancelled ||
                    !loader.retryable()) throw std::runtime_error("Viewer model replay: cancellation was not delivered.");
                retryWithObservers(frame);
            }
            return false;
        }
        if (loader.busy()) return false;

        const auto uploads = frame.assets.getMeshResourceStats().uploadCount - initialUploads_;
        const auto decoded = loader.queue().decodedModels() - initialDecoded_;
        Logger::Info("Model smoke. oldFrames=" + std::to_string(previousFrames_) +
            ", visible=" + std::to_string(previousVisible_) + "->" + std::to_string(frame.visibleItems) +
            ", cancelled=1, subscriptions=" + std::to_string(observed_->count + 1) +
            ", decoded=" + std::to_string(decoded) + ", meshUploads=" + std::to_string(uploads));
        if (!frame.displayed || !previousFrames_ || frame.visibleItems <= previousVisible_ ||
            request_->phase() != ModelPhase::Ready || observed_->count != observerCount ||
            decoded != 1 || uploads != 1 || loader.queue().pending())
            throw std::runtime_error("Viewer model replay: shared upload or presentation failed.");
        for (const auto* node : frame.session.scene().getMeshNodes())
            for (const auto& mesh : node->getMeshes())
                if (mesh->sourceModel == observed_->model) return true;
        throw std::runtime_error("Viewer model replay: the shared model was not attached.");
    }

    void afterClose(ViewerSession& session) override {
        if (!closeDuringUpload_) return;
        auto& loader = session.modelImport();
        if (!request_ || !request_->submittedBytes() || request_->phase() != ModelPhase::Cancelled ||
            request_->reason() != ModelReason::ProjectClosed || loader.busy() || loader.queue().lastFrame().inFlightBytes)
            throw std::runtime_error("Viewer model replay: shutdown did not drain the upload.");
        Logger::Info("Model shutdown drained cancelled upload. bytes=" + std::to_string(request_->submittedBytes()));
    }

private:
    static constexpr unsigned observerCount = 9;
    struct Observations {
        std::shared_ptr<ModelAsset> model;
        std::uint64_t revision = 0;
        unsigned count = 0;
    };

    void retryWithObservers(const ReplayPresentation& frame) {
        auto& loader = frame.session.modelImport();
        initialUploads_ = frame.assets.getMeshResourceStats().uploadCount;
        initialDecoded_ = loader.queue().decodedModels();
        // 场景订阅排在最后。异常退出时队列也会交付取消事件，回调不能借用驱动本身。
        for (unsigned i = 0; i < observerCount; ++i) {
            auto ticket = frame.assets.request(ModelSource{fixture}, i);
            if (!ticket || !ticket->onCompletion([seen = observed_](const ModelCompletion& event) {
                if (event.status != ModelStatus::Ready || !event.model || seen->revision != event.request.assetRevision) return;
                if (!seen->model) seen->model = event.model;
                if (seen->model == event.model) ++seen->count;
            })) throw std::runtime_error("Viewer model replay: observer rejected.");
        }
        loader.retry(frame.session.scene());
        request_ = loader.activeRequest();
        if (!request_) throw std::runtime_error("Viewer model replay: retry rejected.");
        observed_->revision = request_->assetRevision;
        retried_ = true;
    }

    const bool closeDuringUpload_;
    bool retried_ = false;
    std::optional<ModelRequest> request_;
    std::shared_ptr<Observations> observed_ = std::make_shared<Observations>();
    std::size_t initialUploads_ = 0, initialDecoded_ = 0, previousVisible_ = 0;
    unsigned frames_ = 0, previousFrames_ = 0;
};

}
