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

std::optional<double> scaledElapsed(double seconds, double rate) {
    if (!std::isfinite(seconds) || seconds < 0.) return {};
    const auto elapsed = seconds * rate;
    if (!std::isfinite(elapsed)) return {};
    return elapsed;
}

// 只推进时间。检查器提交单步时由播放命令统一求姿，预览配置不复制节点表或生成关节矩阵。
bool advanceTime(const ModelAsset& asset, ModelPlaybackState& next, double elapsed, bool& wrapped) {
    bool running = false;
    // 保留零贡献片段的时间，待其参与混合再推进。它不影响停止条件和运动历史。
    if (next.sample.blend < 1.f &&
        !advanceSample(asset, next.sample.first, elapsed, next.looping, running, wrapped)) return false;
    if (next.sample.blend > 0.f &&
        !advanceSample(asset, next.sample.second, elapsed, next.looping, running, wrapped)) return false;
    // 暂停状态下也可单步。参与混合的时间轴全部到达边界时自动停止。
    next.playing &= running;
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
    bool wrapped = false;
    const auto elapsed = scaledElapsed(elapsedSeconds, state_.rate);
    if (!elapsed) return {};
    auto next = state_;
    if (*elapsed != 0. && !advanceTime(*asset_, next, *elapsed, wrapped)) return {};
    return next;
}

bool ModelPlayback::step(double elapsedSeconds, bool& wrapped) {
    wrapped = false;
    const auto elapsed = scaledElapsed(elapsedSeconds, state_.rate);
    if (!elapsed) return false;
    // 零步长保留固定时刻采集的姿态，不能以时间轴上的旧配置覆盖它。
    if (*elapsed == 0.) return true;
    auto next = state_;
    bool crossedBoundary = false;
    if (!advanceTime(*asset_, next, *elapsed, crossedBoundary) || !publish(std::move(next))) return false;
    wrapped = crossedBoundary;
    return true;
}

NAMESPACE_END
