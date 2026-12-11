#pragma once

#include "RenderFrameOptions.h"
#include <array>
#include <numeric>

NAMESPACE_START

struct DynamicResolutionStatus {
    bool enabled = false;
    bool gpuTimingAvailable = false;
    float targetScale = 1.f;
    std::optional<double> meanGpuMs;
};

class DynamicResolutionController {
public:
    void configure(const RenderFrameOptions& options, glm::ivec2 displayExtent) {
        const auto& config = options.dynamicResolution;
        const float ceiling = options.effectiveRenderScale();
        const float floor = (std::min)(ceiling, positiveOr(config.minimumScale, DynamicResolutionOptions{}.minimumScale));
        const float budget = positiveOr(config.targetGpuMs, DynamicResolutionOptions{}.targetGpuMs);
        const bool sameSettings = enabled_ == config.enabled && ceiling_ == ceiling && floor_ == floor &&
            budget_ == budget && view_ == options.viewId;
        if (sameSettings && displayExtent_ == displayExtent) return;

        enabled_ = config.enabled;
        ceiling_ = ceiling;
        floor_ = floor;
        budget_ = budget;
        displayExtent_ = displayExtent;
        view_ = options.viewId;
        // 调整窗口尺寸时沿用当前倍率，避免连续为一次 resize 分配两套场景目标。
        if (!sameSettings) scale_ = ceiling_;
        cooldown_ = 0;
        clearMeasurements();
    }

    void observe(std::uint64_t tag, double gpuMs) {
        if (!enabled_ || tag != tag_ || !std::isfinite(gpuMs) || gpuMs <= 0.0) return;
        samples_[nextSample_] = gpuMs;
        nextSample_ = (nextSample_ + 1) % samples_.size();
        sampleCount_ = (std::min)(sampleCount_ + 1, samples_.size());
        meanGpuMs_ = std::accumulate(samples_.begin(), samples_.begin() + sampleCount_, 0.0) / sampleCount_;

        if (cooldown_ > 0) {
            --cooldown_;
            return;
        }
        if (sampleCount_ < samples_.size()) return;

        float nextScale = scale_;
        if (*meanGpuMs_ > budget_ * 1.08) nextScale = (std::max)(floor_, scale_ - scaleStep);
        if (*meanGpuMs_ < budget_ * .85) nextScale = (std::min)(ceiling_, scale_ + scaleStep);
        if (nextScale == scale_) return;
        scale_ = nextScale;
        cooldown_ = cooldownSamples;
        // 保留新档位自己的样本，丢弃仍在 GPU 队列中的旧档位计时。
        clearMeasurements();
    }

    std::uint64_t timingTag() const { return tag_; }
    float targetScale() const { return scale_; }
    DynamicResolutionStatus status(bool available) const { return {enabled_, available, scale_, meanGpuMs_}; }

private:
    static float positiveOr(float value, float fallback) {
        return std::isfinite(value) && value > 0.f ? value : fallback;
    }

    void clearMeasurements() {
        ++tag_;
        sampleCount_ = 0;
        nextSample_ = 0;
        meanGpuMs_.reset();
    }

    static constexpr float scaleStep = 1.f / 16.f;
    static constexpr int cooldownSamples = 12;
    std::array<double, 8> samples_{};
    std::size_t sampleCount_ = 0;
    std::size_t nextSample_ = 0;
    std::optional<double> meanGpuMs_;
    std::uint64_t tag_ = 0;
    int cooldown_ = 0;
    bool enabled_ = false;
    float ceiling_ = 1.f;
    float floor_ = .5f;
    float budget_ = DynamicResolutionOptions{}.targetGpuMs;
    float scale_ = 1.f;
    glm::ivec2 displayExtent_{0};
    RenderViewId view_;
};

NAMESPACE_END
