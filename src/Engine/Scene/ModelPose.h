#pragma once

#include <Base/Constants.h>
#include <cstddef>
#include <glm/glm.hpp>
#include <optional>
#include <vector>

NAMESPACE_START

struct ModelAsset;

struct ModelClipSample {
    std::size_t clip;
    double seconds;
};

struct ModelPoseSample {
    // 空片段表示静止姿态。两端时间都是源秒值，循环、跳转和时钟由实例管理。
    std::optional<ModelClipSample> first;
    std::optional<ModelClipSample> second;
    float blend = 0.f;
};

struct ModelNodePose {
    glm::mat4 local{1.f};
    // 父先子后合成，使用列向量。模型空间包含导入根的单位变换，不含实例放置。
    glm::mat4 model{1.f};
    // 外层索引匹配 ModelNodeAsset::meshIndices，内层索引匹配对应网格的 morph 目标。
    std::vector<std::vector<float>> morphWeights;
};

struct ModelPose {
    // 索引匹配传入的 ModelAsset::nodes。结果持有自己的数据。
    std::vector<ModelNodePose> nodes;
};

// 对已发布模型求值。采样请求、节点表或结果无效时返回空值。
std::optional<ModelPose> sampleModelPose(const ModelAsset& asset, const ModelPoseSample& sample = {});

NAMESPACE_END
