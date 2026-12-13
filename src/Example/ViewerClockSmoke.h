#pragma once

#include "ViewerSession.h"
#include <stdexcept>

namespace realtimerenderingengine {

// 用实际 Viewer 导入和呈现场景，只替换硬件时钟的取样序列。
class ViewerClockSmoke {
public:
    explicit ViewerClockSmoke(bool enabled) : enabled_(enabled) {}

    double frameTime(double monotonicSeconds, ViewerSession& session) {
        if (!enabled_) return monotonicSeconds;
        auto& scene = session.scene();
        if (!root_) {
            if (session.modelImport().status() != "Model loaded") return 0.;
            root_ = scene.getRootChildren().back()->getId();
            const auto* playback = scene.modelPlayback(root_);
            if (!playback || !playback->state().sample.first)
                throw std::runtime_error("Viewer clock smoke: fixture has no selected clip.");
        }
        constexpr std::array times{0., .25, 12.375, 12.625, 12.875};
        if (sample_ == 2) session.suspendFrame();
        if (sample_ == 3 || sample_ == 4) {
            auto state = scene.modelPlayback(root_)->state();
            state.playing = sample_ == 4;
            if (!scene.setModelPlayback(root_, state)) throw std::runtime_error("Viewer clock smoke: playback command failed.");
        }
        return times.at(sample_);
    }

    bool presented(ViewerSession& session, float sceneSeconds, bool displayed, double frameStart) {
        if (!enabled_) return false;
        if (!root_) {
            if (++waitingFrames_ > 240 || session.modelImport().retryable())
                throw std::runtime_error("Viewer clock smoke: fixture did not load.");
            return false;
        }
        // Example 片段以源秒 0 和 1 将节点 1 的 morph 权重从 0 线性插值到 1。
        constexpr std::array expected{0., .25, .25, .25, .5};
        constexpr std::array expectedScene{0.f, .25f, .25f, .5f, .75f};
        const auto* playback = session.scene().modelPlayback(root_);
        const double seconds = playback->state().sample.first.value().seconds;
        const auto node = playback->asset().animations.at(0).tracks.at(1).node;
        const float weight = playback->pose()->nodes.at(node).morphWeights.at(0).at(0);
        Logger::Info("Viewer clock smoke. sample=" + std::to_string(sample_) +
            ", seconds=" + std::to_string(seconds) + ", morph=" + std::to_string(weight) +
            ", scene=" + std::to_string(sceneSeconds) + ", presented=" + std::to_string(displayed) +
            ", wall frame start=" + std::to_string(frameStart));
        if (!displayed || !(std::abs(seconds - expected.at(sample_)) <= 1e-9) ||
            !(std::abs(weight - expected.at(sample_)) <= 1e-6) || sceneSeconds != expectedScene.at(sample_))
            throw std::runtime_error("Viewer clock smoke: unexpected pose or presentation.");
        passed_ = ++sample_ == expected.size();
        return passed_;
    }
    bool succeeded() const { return !enabled_ || passed_; }

private:
    bool enabled_;
    bool passed_ = false;
    SceneNode::Id root_ = 0;
    std::size_t sample_ = 0;
    unsigned waitingFrames_ = 0;
};

}
