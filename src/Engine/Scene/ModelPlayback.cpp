#include "ModelPlayback.h"

#include <Assets/AssetTypes.h>
#include <algorithm>
#include <cmath>
#include <utility>

NAMESPACE_START

namespace {
bool sameSample(const std::optional<ModelClipSample>& a, const std::optional<ModelClipSample>& b) {
    if (bool(a) != bool(b)) return false;
    return !a || (a->clip == b->clip && a->seconds == b->seconds);
}

bool clampSample(const ModelAsset& asset, std::optional<ModelClipSample>& sample) {
    if (!sample) return true;
    if (sample->clip >= asset.animations.size() || !std::isfinite(sample->seconds)) return false;
    const auto duration = asset.animations[sample->clip].durationSeconds;
    if (!std::isfinite(duration) || duration < 0.) return false;
    sample->seconds = std::clamp(sample->seconds, 0., duration);
    return true;
}

bool advanceSample(const ModelAsset& asset, std::optional<ModelClipSample>& sample, double elapsed,
    bool looping, bool& running, bool& wrapped) {
    if (!sample) return true;
    const auto duration = asset.animations[sample->clip].durationSeconds;
    if (duration == 0.) return true;
    auto seconds = sample->seconds + elapsed;
    if (!std::isfinite(seconds)) return false;
    if (looping && (seconds >= duration || seconds < 0.)) {
        seconds = std::fmod(seconds, duration);
        if (seconds < 0.) seconds += duration;
        wrapped = true;
    }
    sample->seconds = std::clamp(seconds, 0., duration);
    running |= looping || (elapsed > 0. ? sample->seconds < duration : sample->seconds > 0.);
    return true;
}
}

ModelPlayback::ModelPlayback(std::shared_ptr<const ModelAsset> asset, std::shared_ptr<const ModelPose> pose,
    std::vector<std::uint64_t> nodes)
    : asset_(std::move(asset)), pose_(std::move(pose)), nodes_(std::move(nodes)) {}

bool ModelPlayback::publish(ModelPlaybackState next) {
    auto& sample = next.sample;
    if (!std::isfinite(next.rate) || !std::isfinite(sample.blend) || sample.blend < 0.f || sample.blend > 1.f ||
        !clampSample(*asset_, sample.first) || !clampSample(*asset_, sample.second)) return false;
    if (capturePose_ || sample.blend != state_.sample.blend ||
        (sample.blend < 1.f && !sameSample(sample.first, state_.sample.first)) ||
        (sample.blend > 0.f && !sameSample(sample.second, state_.sample.second)) ||
        next.morphOverrides != state_.morphOverrides) {
        auto candidate = sampleModelPose(*asset_, sample);
        if (!candidate) return false;
        for (const auto& [key, value] : next.morphOverrides) {
            const auto [node, attachment, target] = key;
            if (!std::isfinite(value) || node >= candidate->nodes.size()) return false;
            auto& weights = candidate->nodes[node].morphWeights;
            if (attachment >= weights.size() || target >= weights[attachment].size()) return false;
            weights[attachment][target] = value;
        }
        pose_ = std::make_shared<const ModelPose>(std::move(*candidate));
    }
    capturePose_ = false;
    state_ = std::move(next);
    return true;
}

std::optional<ModelPlaybackState> ModelPlayback::stepped(double elapsedSeconds) const {
    auto candidate = *this;
    bool wrapped = false;
    if (!candidate.step(elapsedSeconds, wrapped)) return {};
    return std::move(candidate.state_);
}

bool ModelPlayback::step(double elapsedSeconds, bool& wrapped) {
    wrapped = false;
    if (!std::isfinite(elapsedSeconds) || elapsedSeconds < 0.) return false;
    const auto elapsed = elapsedSeconds * state_.rate;
    if (!std::isfinite(elapsed)) return false;
    if (elapsed == 0.) return true;
    auto next = state_;
    bool running = false;
    // 保留零贡献片段的时间，待其参与混合再推进。它不影响停止条件和运动历史。
    if (next.sample.blend < 1.f &&
        !advanceSample(*asset_, next.sample.first, elapsed, next.looping, running, wrapped)) return false;
    if (next.sample.blend > 0.f &&
        !advanceSample(*asset_, next.sample.second, elapsed, next.looping, running, wrapped)) return false;
    // 暂停状态下也可单步。参与混合的时间轴全部到达边界时自动停止。
    next.playing &= running;
    return publish(std::move(next));
}

NAMESPACE_END
