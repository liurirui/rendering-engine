#pragma once

#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <algorithm>
#include <cmath>
#include <Application/ProjectDocument.h>
#include <Engine/Base/Logger.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Renderer/RenderQueue.h>
#include <utility>

namespace realtimerenderingengine {

struct ViewerImportOptions {
    std::string path;
    bool smoke = false;
    bool closeDuringUpload = false;
    bool play = false;
    bool keepWorkbenchInSmoke = false;
};

// 当前 Viewer 每个项目独占一个资产管理器和场景。导入目标为发起请求时的场景根。
class ViewerModelImport {
public:
    ViewerModelImport(AssetManager& assets, Scene& scene, const ViewerImportOptions& options)
        : assets_(assets), queue_(assets.initializeModelRequests(scene.getInstanceId(), 8, makeModelExecutor({8, 1, 2}))),
          smoke_(options.smoke), closeDuringUpload_(options.closeDuringUpload), play_(options.play) {
        if (smoke_) start(scene, "tests/fixtures/packed.gltf");
        else if (!options.path.empty()) start(scene, options.path);
    }

    ~ViewerModelImport() { close(); }

    void close() {
        queue_.close();
        while (auto event = queue_.poll()) {
            if (active_ && event->request.subscriptionId == active_->subscriptionId &&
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
        if (smoke_ && cancelled_) {
            // 重试时另有九个消费者订阅同一模型，只有最后的场景订阅负责挂接。
            initialUploads_ = assets_.getMeshResourceStats().uploadCount;
            initialDecoded_ = queue_.decodedModels();
            for (std::uint64_t i = 0; i < 9; ++i) {
                auto ticket = assets_.request(ModelSource{path_}, i);
                if (!ticket || !ticket->onCompletion([this](const ModelCompletion& event) {
                    if (!observed_) observed_ = event.model;
                    if (active_ && event.status == ModelStatus::Ready && observed_ == event.model &&
                        active_->assetRevision == event.request.assetRevision) ++observedCount_;
                })) return;
            }
        }
        active_ = assets_.request(ModelSource{path_}, scene.getInstanceId());
        allowRetry_ = !active_;
        status_ = active_ ? "Queued" : "Request rejected";
    }

    ModelLoadQueue& queue() { return queue_; }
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
        // 冒烟测试让三个资源分别占一帧，验证取消和重试期间旧场景仍在呈现。
        auto event = queue_.poll(smoke_ ? UploadBudget{1, 100.0} : UploadBudget{});
        if (!active_) return;
        if (uploaded_ != active_->submittedBytes()) {
            uploaded_ = active_->submittedBytes();
            status_ = "Uploading model (" + std::to_string(uploaded_) + " bytes)";
            if (smoke_ && !closeDuringUpload_ && !cancelled_ && !event) cancel();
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
            event->request.consumerId == active_->consumerId &&
            (!observed_ || observed_ == event->model);
        active_.reset();
        attached_ = matches && event->status == ModelStatus::Ready && event->model &&
            (document ? document->attachModel(*event->model) :
                scene.attachModel(*event->model, event->request.consumerId));
        if (attached_) {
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
                    if (playCamera) framePlayback(scene, root, *playCamera);
                    const auto& firstName = event->model->animations.front().name;
                    Logger::Info("Viewer model animation playing. path=" + path_ +
                        ", clip=" + (firstName.empty() ? "Clip 1" : firstName));
                }
            }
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
            const auto uploads = assets_.getMeshResourceStats().uploadCount - initialUploads_;
            const auto decoded = queue_.decodedModels() - initialDecoded_;
            passed_ = cancelled_ && previousFrames_ > 0 && stats.visibleItems > previousVisible_ &&
                observedCount_ == 9 && decoded == 1 && uploads == 1 && !queue_.pending();
            Logger::Info("Model smoke. oldFrames=" + std::to_string(previousFrames_) +
                ", visible=" + std::to_string(previousVisible_) + "->" + std::to_string(stats.visibleItems) +
                ", cancelled=" + std::to_string(cancelled_) + ", subscriptions=" +
                std::to_string(observedCount_ + 1) + ", decoded=" + std::to_string(decoded) +
                ", meshUploads=" + std::to_string(uploads));
            return true;
        }
        return !busy() || ++frames_ > 240;
    }
    bool succeeded() const { return !smoke_ || passed_; }

private:
    static void framePlayback(Scene& scene, SceneNode::Id root, Camera& camera) {
        scene.updateWorldTransforms();
        Bounds worldBounds;
        for (const auto* node : scene.getMeshNodes()) {
            if (scene.modelPlaybackRootId(node->getId()) != root) continue;
            for (const auto& mesh : node->getMeshes()) {
                const auto& world = node->getTransform().worldMatrix();
                auto bounds = mesh->localBounds.transformed(world);
                if (const auto pose = scene.modelMeshPose(*node, *mesh)) {
                    const auto& source = *mesh->geometryAsset();
                    const auto range = mesh->range.value_or(MeshRange{0, static_cast<std::uint32_t>(source.indices.size())});
                    bounds = posedMeshBounds(source, *pose, range, world);
                }
                if (!bounds.isValid()) continue;
                worldBounds.encapsulate(bounds.min);
                worldBounds.encapsulate(bounds.max);
            }
        }
        if (!worldBounds.isValid()) return;
        const float radius = glm::length(worldBounds.extents());
        if (!(radius > 0.f) || !std::isfinite(radius)) return;
        // 预览相机以初始可见姿态的包围球构图，随后由正常宿主输入控制。
        const float halfFov = glm::radians(.5f * camera.verticalFov());
        const auto distance = (std::max)(4.f * Camera::nearPlane, 1.15f * radius / std::sin(halfFov));
        if (!std::isfinite(distance) || distance + worldBounds.extents().z >= Camera::farPlane) {
            Logger::Info("Viewer retained its camera because the posed model does not fit the view depth range.");
            return;
        }
        camera.setPosition(worldBounds.center() + glm::vec3(0.f, 0.f, distance));
        camera.setOrientation(-90.f, 0.f);
    }

    AssetManager& assets_;
    ModelLoadQueue& queue_;
    std::shared_ptr<ModelAsset> observed_;
    std::size_t initialDecoded_ = 0, initialUploads_ = 0, observedCount_ = 0;
    std::optional<ModelRequest> active_;
    std::string path_, status_;
    std::size_t uploaded_ = 0;
    bool smoke_, closeDuringUpload_, play_;
    bool allowRetry_ = false;
    bool cancelled_ = false, attached_ = false, passed_ = false;
    unsigned int previousFrames_ = 0, previousVisible_ = 0, frames_ = 0;
};

}
