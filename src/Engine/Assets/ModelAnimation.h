#pragma once

#include "ModelDeformation.h"
#include <glm/gtc/quaternion.hpp>

NAMESPACE_START

enum class AnimationProperty { Translation, Rotation, Scale, MorphWeights };
enum class AnimationInterpolation { Step, Linear, CubicSpline, ImportedSamples };
enum class AnimationBoundary { Rest, Clamp, Extrapolate, Repeat };

struct ModelNodeTrs {
    glm::vec3 translation{0.f};
    glm::quat rotation{1.f, 0.f, 0.f, 0.f};
    glm::vec3 scale{1.f};
};

struct ModelAnimationTrack {
    ModelNodeIndex node = noModelNode;
    AnimationProperty property = AnimationProperty::Translation;
    AnimationInterpolation interpolation = AnimationInterpolation::Linear;
    std::vector<double> seconds;
    std::size_t components = 0;
    // 每键的分量连续存储。旋转顺序为 XYZW，三次样条每键依次保存入切线、值和出切线。
    std::vector<float> values;
    // glTF 在输入范围外钳制。其他来源可声明回到绑定节点的静止值、外推或重复。
    AnimationBoundary before = AnimationBoundary::Clamp;
    AnimationBoundary after = AnimationBoundary::Clamp;
};

struct ModelAnimationClip {
    std::string name;
    double durationSeconds = 0.0;
    std::vector<ModelAnimationTrack> tracks;
};

NAMESPACE_END
