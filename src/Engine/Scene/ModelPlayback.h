#pragma once

#include "ModelPose.h"
#include <array>
#include <cstdint>
#include <map>
#include <memory>

NAMESPACE_START

class Scene;

// 节点、挂接序号和目标均按共享 ModelAsset 的来源索引。覆盖值只属于当前实例。
using ModelMorphKey = std::array<std::size_t, 3>;

struct ModelPlaybackState {
    ModelPoseSample sample;
    double rate = 1.;
    bool playing = false;
    bool looping = true;
    std::map<ModelMorphKey, float> morphOverrides;
};

// 模型实例根节点持有播放器和当前姿态。模型资源继续跨实例共享。
class ModelPlayback {
public:
    const ModelAsset& asset() const { return *asset_; }
    const ModelPlaybackState& state() const { return state_; }
    // 计算下一次单步的配置，不改变当前播放器。elapsedSeconds 为非负实秒。
    std::optional<ModelPlaybackState> stepped(double elapsedSeconds) const;
    const std::shared_ptr<const ModelPose>& pose() const { return pose_; }

private:
    friend class Scene;
    ModelPlayback(std::shared_ptr<const ModelAsset> asset, std::shared_ptr<const ModelPose> pose,
        std::vector<std::uint64_t> nodes);
    bool publish(ModelPlaybackState next);
    bool step(double elapsedSeconds, bool& wrapped);

    std::shared_ptr<const ModelAsset> asset_;
    std::shared_ptr<const ModelPose> pose_;
    std::vector<std::uint64_t> nodes_;
    // 固定时刻采集只改变显示姿态。下一次发布配置时须重新采样，不能复用采集姿态。
    bool capturePose_ = false;
    ModelPlaybackState state_;
};

NAMESPACE_END
