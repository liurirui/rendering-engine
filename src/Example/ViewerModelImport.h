#pragma once

#include <Engine/Assets/ModelLoadQueue.h>
#include <Engine/Base/Logger.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Renderer/RenderQueue.h>
#include <utility>

namespace realtimerenderingengine {

struct ViewerImportOptions {
    std::string path;
    bool smoke = false;
    bool closeDuringUpload = false;
};

// 当前 Viewer 每个项目独占一个资产管理器和场景。导入目标为发起请求时的场景根。
class ViewerModelImport {
public:
    ViewerModelImport(AssetManager& assets, Scene& scene, const ViewerImportOptions& options)
        : queue_(assets, scene.getInstanceId(), 8, makeModelExecutor({8, 1, 2})),
          smoke_(options.smoke), closeDuringUpload_(options.closeDuringUpload) {
        if (smoke_) start(scene, "tests/fixtures/packed.gltf");
        else if (!options.path.empty()) start(scene, options.path);
    }

    ~ViewerModelImport() { close(); }

    void close() {
        queue_.close();
        while (auto event = queue_.poll()) {
            if (active_ && event->request.assetRevision == active_->assetRevision &&
                event->status == ModelStatus::Cancelled) {
                active_.reset();
                if (closeDuringUpload_ && uploaded_ && !queue_.lastFrame().inFlightBytes) {
                    passed_ = true;
                    Logger::Info("Model shutdown drained cancelled upload. bytes=" + std::to_string(uploaded_));
                }
            }
        }
    }

    void start(Scene& scene, std::string path) {
        if (active_ || path.empty()) return;
        attached_ = false;
        uploaded_ = 0;
        path_ = std::move(path);
        active_ = queue_.request(ModelSource{path_}, scene.getInstanceId(), ModelLoadMode::ReuseMatching);
        status_ = active_ ? "Reading model" : "Request rejected";
    }

    bool busy() const { return active_.has_value(); }
    bool retryable() const { return !busy() && !path_.empty() && !attached_; }
    const std::string& status() const { return status_; }

    void cancel() {
        if (active_ && queue_.cancel(*active_)) status_ = "Cancelling";
    }
    void retry(Scene& scene) {
        if (retryable()) start(scene, path_);
    }

    void advance(Scene& scene) {
        if (!active_) return;
        if (active_->consumerId != scene.getInstanceId()) cancel();
        // 冒烟测试让三个资源分别占一帧，验证取消和重试期间旧场景仍在呈现。
        auto event = queue_.poll(smoke_ ? UploadBudget{1, 100.0} : UploadBudget{});
        const auto& stats = queue_.lastFrame();
        if (stats.submittedCount) {
            uploaded_ += stats.submittedBytes;
            status_ = "Uploading model (" + std::to_string(uploaded_) + " bytes)";
            if (smoke_ && !closeDuringUpload_ && !cancelled_ && !event) cancel();
        }
        if (!event) return;
        const bool matches = event->request.projectGeneration == scene.getInstanceId() &&
            event->request.assetRevision == active_->assetRevision &&
            event->request.consumerId == active_->consumerId;
        active_.reset();
        attached_ = matches && event->status == ModelStatus::Ready && event->model &&
            scene.attachModel(*event->model, event->request.consumerId);
        if (attached_) {
            status_ = "Model loaded";
            Logger::Info("Viewer model attached. path=" + path_ + ", bytes=" + std::to_string(uploaded_));
        } else if (event->status == ModelStatus::Cancelled) {
            status_ = "Import cancelled";
            if (smoke_ && !cancelled_) {
                cancelled_ = true;
                retry(scene);
            }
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
            status_ = "Import failed";
            Logger::Error("Viewer model import failed. path=" + path_);
        }
    }

    // 使用已呈现的帧验证载入前后可见实例数。普通交互不依赖测试的退出条件。
    bool presented(const RenderStats& stats, bool displayed) {
        if (!smoke_) return false;
        if (closeDuringUpload_) return (displayed && uploaded_ && busy()) || ++frames_ > 240;
        if (displayed && !attached_) {
            previousVisible_ = stats.visibleItems;
            ++previousFrames_;
        }
        if (displayed && attached_) {
            passed_ = cancelled_ && previousFrames_ > 0 && stats.visibleItems > previousVisible_;
            Logger::Info("Model smoke. oldFrames=" + std::to_string(previousFrames_) +
                ", visible=" + std::to_string(previousVisible_) + "->" + std::to_string(stats.visibleItems) +
                ", cancelled=" + std::to_string(cancelled_));
            return true;
        }
        return !busy() || ++frames_ > 240;
    }
    bool succeeded() const { return !smoke_ || passed_; }

private:
    ModelLoadQueue queue_;
    std::optional<ModelRequest> active_;
    std::string path_, status_;
    std::size_t uploaded_ = 0;
    bool smoke_, closeDuringUpload_;
    bool cancelled_ = false, attached_ = false, passed_ = false;
    unsigned int previousFrames_ = 0, previousVisible_ = 0, frames_ = 0;
};

}
