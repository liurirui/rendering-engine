#pragma once

#include "ModelPose.h"
#include <cstdint>
#include <memory>

NAMESPACE_START

class Scene;

struct ModelPlaybackState {
    ModelPoseSample sample;
    double rate = 1.;
    bool playing = false;
    bool looping = true;
};

// 模型实例根节点持有播放器和当前姿态。模型资源继续跨实例共享。
class ModelPlayback {
public:
    const ModelAsset& asset() const { return *asset_; }
    const ModelPlaybackState& state() const { return state_; }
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
    ModelPlaybackState state_;
};

NAMESPACE_END
