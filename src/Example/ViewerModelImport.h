#pragma once

#include "ViewerScene.h"

#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Application/ProjectDocument.h>
#include <Engine/Base/Logger.h>
#include <Engine/Scene/Scene.h>
#include <utility>

namespace realtimerenderingengine {

struct ViewerImportOptions {
    std::string path;
    bool play = false;
    UploadBudget budget;
};

// 当前 Viewer 每个项目独占一个资产管理器和场景。导入目标为发起请求时的场景根。
class ViewerModelImport {
public:
    ViewerModelImport(AssetManager& assets, Scene& scene, const ViewerImportOptions& options)
        : assets_(assets), queue_(assets.initializeModelRequests(scene.getInstanceId(), 8, makeModelExecutor({8, 1, 2}))),
          budget_(options.budget), play_(options.play) {
        if (!options.path.empty()) start(scene, options.path);
    }

    ~ViewerModelImport() { close(); }

    void close() {
        queue_.close();
        // 关闭仍要交付项目内其他订阅的终态，不能丢弃队列中已提交的上传。
        while (queue_.poll()) {}
        active_.reset();
    }

    void start(Scene& scene, std::string path) {
        if (active_ || path.empty()) return;
        uploaded_ = 0;
        path_ = std::move(path);
        active_ = assets_.request(ModelSource{path_}, scene.getInstanceId());
        allowRetry_ = !active_;
        status_ = active_ ? "Queued" : "Request rejected";
    }

    ModelLoadQueue& queue() { return queue_; }
    // 票据副本只跟踪该次订阅的进度，不持有模型或场景。
    std::optional<ModelRequest> activeRequest() const { return active_; }
    bool busy() const { return active_.has_value(); }
    bool retryable() const { return !busy() && allowRetry_; }
    const std::string& status() const { return status_; }

    void cancel() {
        if (active_ && queue_.cancel(*active_)) status_ = "Cancelling";
    }
    void retry(Scene& scene) {
        if (retryable()) start(scene, path_);
    }

    void advance(Scene& scene, ProjectDocument* document = nullptr, Camera* playCamera = nullptr) {
        if (!queue_.pending()) return;
        if (active_ && active_->consumerId != scene.getInstanceId()) cancel();
        auto event = queue_.poll(budget_);
        if (!active_) return;
        if (uploaded_ != active_->submittedBytes()) {
            uploaded_ = active_->submittedBytes();
            status_ = "Uploading model (" + std::to_string(uploaded_) + " bytes)";
        }
        if (!event) {
            switch (active_->phase()) {
            case ModelPhase::Reading: status_ = "Reading model"; break;
            case ModelPhase::Decoding: status_ = "Decoding model"; break;
            case ModelPhase::WaitingForUpload: if (!uploaded_) status_ = "Waiting for upload"; break;
            case ModelPhase::InFlight: status_ = "GPU upload (" + std::to_string(uploaded_) + " bytes)"; break;
            case ModelPhase::Cancelling: status_ = "Cancelling"; break;
            default: break;
            }
            return;
        }
        // 项目内其他消费者由各自的票据回调接收结果，只有本次场景请求可以改变挂接状态。
        if (event->request.subscriptionId != active_->subscriptionId) return;
        allowRetry_ = event->request.retryable();
        const bool matches = event->request.projectGeneration == scene.getInstanceId() &&
            event->request.assetRevision == active_->assetRevision &&
            event->request.consumerId == active_->consumerId;
        active_.reset();
        const bool attached = matches && event->status == ModelStatus::Ready && event->model &&
            (document ? document->addModel(*event->model) != 0 :
                scene.attachModel(*event->model, event->request.consumerId));
        if (attached) {
            status_ = "Model loaded";
            if (play_ && !event->model->animations.empty()) {
                const auto root = scene.getRootChildren().back()->getId();
                ModelPlaybackState state;
                state.sample.first = ModelClipSample{0, 0.};
                state.playing = true;
                if (!scene.setModelPlayback(root, state)) {
                    status_ = "Model loaded; playback unavailable";
                    Logger::Warn("Could not start Viewer model animation. path=" + path_);
                } else {
                    if (playCamera) frameViewerModel(scene, *scene.findNode(root), *playCamera);
                    const auto& firstName = event->model->animations.front().name;
                    Logger::Info("Viewer model animation playing. path=" + path_ +
                        ", clip=" + (firstName.empty() ? "Clip 1" : firstName));
                }
            }
            Logger::Info("Viewer model attached. path=" + path_ + ", bytes=" + std::to_string(uploaded_));
        } else if (event->status == ModelStatus::Cancelled) {
            status_ = "Import cancelled";
        } else {
            if (event->error) {
                try {
                    std::rethrow_exception(event->error);
                } catch (const std::exception& error) {
                    Logger::Error(std::string("Model import exception: ") + error.what());
                } catch (...) {
                    Logger::Error("Unknown model import exception.");
                }
            }
            status_ = event->request.reason() == ModelReason::PayloadLimit ?
                "解码数据超出项目预算，请减少并发或缩小资源后重试" : "Import failed";
            Logger::Error("Viewer model import failed. path=" + path_);
        }
    }

private:
    AssetManager& assets_;
    ModelLoadQueue& queue_;
    UploadBudget budget_;
    std::optional<ModelRequest> active_;
    std::string path_, status_;
    std::size_t uploaded_ = 0;
    bool play_;
    bool allowRetry_ = false;
};

}
