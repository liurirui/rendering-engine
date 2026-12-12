#include "ModelPose.h"

#include <Assets/AssetTypes.h>
#include <algorithm>
#include <cmath>
#include <glm/gtc/matrix_transform.hpp>

NAMESPACE_START

namespace {
struct SampledNode {
    std::optional<glm::vec3> translation;
    std::optional<glm::quat> rotation;
    std::optional<glm::vec3> scale;
    std::vector<float> weights;
};

struct KeySpan {
    std::size_t left;
    std::size_t right;
    double factor = 0.;
    double duration = 0.;
    bool rest = false;
};

std::optional<KeySpan> selectKeys(const ModelAnimationTrack& track, double seconds) {
    const auto& times = track.seconds;
    const auto earliest = times.front();
    const auto latest = times.back();
    const auto last = times.size() - 1;
    const auto keyAfter = [&times](double time) {
        return std::size_t(std::upper_bound(times.begin(), times.end(), time) - times.begin());
    };
    const auto first = keyAfter(earliest) - 1;
    if (seconds < earliest || seconds > latest) {
        const bool before = seconds < earliest;
        const auto boundary = before ? track.before : track.after;
        if (boundary == AnimationBoundary::Rest) return KeySpan{0, 0, 0., 0., true};
        const auto end = before ? first : last;
        if (boundary == AnimationBoundary::Clamp || first == last) return KeySpan{end, end};
        if (boundary == AnimationBoundary::Repeat) {
            const auto duration = latest - earliest;
            if (!std::isfinite(duration) || !std::isfinite(seconds - earliest)) return {};
            auto elapsed = std::fmod(seconds - earliest, duration);
            if (elapsed < 0.) elapsed += duration;
            seconds = earliest + elapsed;
        } else {
            // 相同时间使用最后一个样本。外推取相邻的两个不同时间，避免除以零。
            const auto left = before ? first :
                std::size_t(std::lower_bound(times.begin(), times.end(), latest) - times.begin() - 1);
            const auto right = before ? keyAfter(times[first + 1]) - 1 : last;
            const auto duration = times[right] - times[left];
            return KeySpan{left, right, (seconds - times[left]) / duration, duration};
        }
    }

    const auto rightGroup = keyAfter(seconds);
    const auto left = rightGroup - 1;
    if (left == last || seconds == times[left] || track.interpolation == AnimationInterpolation::Step)
        return KeySpan{left, left};
    const auto right = keyAfter(times[rightGroup]) - 1;
    const auto duration = times[right] - times[left];
    return KeySpan{left, right, (seconds - times[left]) / duration, duration};
}

struct TrackValues {
    const ModelAnimationTrack& track;
    KeySpan keys;

    double at(std::size_t key, std::size_t entry, std::size_t component) const {
        const auto entries = track.interpolation == AnimationInterpolation::CubicSpline ? 3u : 1u;
        return track.values[(key * entries + entry) * track.components + component];
    }

    double component(std::size_t index) const {
        if (track.interpolation != AnimationInterpolation::CubicSpline) {
            const auto left = at(keys.left, 0, index);
            if (keys.left == keys.right) return left;
            return left + (at(keys.right, 0, index) - left) * keys.factor;
        }
        const auto left = at(keys.left, 1, index);
        if (keys.left == keys.right) return left;
        const auto t = keys.factor;
        const auto t2 = t * t;
        const auto t3 = t2 * t;
        // Hermite 的切线以每秒变化量存储，乘实际键间秒数后再求值。
        return (2. * t3 - 3. * t2 + 1.) * left + (-2. * t3 + 3. * t2) * at(keys.right, 1, index) +
            keys.duration * ((t3 - 2. * t2 + t) * at(keys.left, 2, index) + (t3 - t2) * at(keys.right, 0, index));
    }
};

std::optional<glm::dquat> unitRotation(const glm::dquat& rotation) {
    const auto length = glm::length(rotation);
    if (!std::isfinite(length) || length == 0.) return {};
    return rotation / length;
}

std::optional<glm::dquat> sampleRotation(const TrackValues& values) {
    const auto& keys = values.keys;
    if (keys.left == keys.right || values.track.interpolation == AnimationInterpolation::CubicSpline) {
        // 三次样条的符号属于控制数据。逐分量求值后归一化，不能逐键换符号。
        return unitRotation(glm::dquat(values.component(3), values.component(0), values.component(1), values.component(2)));
    }

    const auto rotationAt = [&values](std::size_t key) {
        return unitRotation(glm::dquat(values.at(key, 0, 3), values.at(key, 0, 0), values.at(key, 0, 1), values.at(key, 0, 2)));
    };
    const auto left = rotationAt(keys.left);
    const auto right = rotationAt(keys.right);
    if (!left || !right) return {};
    return unitRotation(glm::slerp(*left, *right, keys.factor));
}

bool sampleTrack(SampledNode& node, const ModelAnimationTrack& track, double seconds) {
    const auto entries = track.interpolation == AnimationInterpolation::CubicSpline ? 3u : 1u;
    if (track.seconds.empty() || !track.components ||
        track.seconds.size() > track.values.size() / entries / track.components ||
        track.seconds.size() * entries * track.components != track.values.size()) return false;
    const auto keys = selectKeys(track, seconds);
    if (!keys || !std::isfinite(keys->factor) || !std::isfinite(keys->duration)) return false;
    if (keys->rest) return true;
    const TrackValues values{track, *keys};
    if (track.property == AnimationProperty::MorphWeights) {
        node.weights.resize(track.components);
        for (std::size_t i = 0; i < track.components; ++i) {
            node.weights[i] = static_cast<float>(values.component(i));
            if (!std::isfinite(node.weights[i])) return false;
        }
        return true;
    }
    if (track.property == AnimationProperty::Rotation) {
        if (track.components != 4) return false;
        const auto rotation = sampleRotation(values);
        if (!rotation) return false;
        node.rotation = glm::quat(*rotation);
        return true;
    }
    if (track.components != 3) return false;
    const glm::vec3 vector(values.component(0), values.component(1), values.component(2));
    if (track.property == AnimationProperty::Translation) node.translation = vector;
    else node.scale = vector;
    return true;
}

bool sampleClip(const ModelAsset& asset, const std::optional<ModelClipSample>& sample, std::vector<SampledNode>& nodes) {
    if (!sample) return true;
    if (sample->clip >= asset.animations.size() || !std::isfinite(sample->seconds)) return false;
    nodes.resize(asset.nodes.size());
    for (const auto& track : asset.animations[sample->clip].tracks) {
        if (track.node >= nodes.size() || !sampleTrack(nodes[track.node], track, sample->seconds)) return false;
    }
    return true;
}

bool readRestBasis(const glm::mat4& local, ModelNodeTrs& rest) {
    if (local[0].w != 0.f || local[1].w != 0.f || local[2].w != 0.f || local[3].w != 1.f) return false;
    glm::dmat3 axes{glm::dvec3(local[0]), glm::dvec3(local[1]), glm::dvec3(local[2])};
    glm::dvec3 scale;
    for (glm::length_t i = 0; i < 3; ++i) {
        scale[i] = glm::length(axes[i]);
        if (!std::isfinite(scale[i]) || scale[i] == 0.) return false;
        axes[i] /= scale[i];
    }
    // 在单位基轴上判断剪切，不把模型单位、非均匀缩放与奇异性混淆。
    constexpr double orthogonalityTolerance = 1e-5;
    if (std::abs(glm::dot(axes[0], axes[1])) > orthogonalityTolerance ||
        std::abs(glm::dot(axes[0], axes[2])) > orthogonalityTolerance ||
        std::abs(glm::dot(axes[1], axes[2])) > orthogonalityTolerance) return false;
    if (glm::determinant(axes) < 0.) {
        // 旧格式只有矩阵时，沿用 GLM 将反射分配到三轴负缩放的约定。
        axes = -axes;
        scale = -scale;
    }
    rest.scale = glm::vec3(scale);
    rest.rotation = glm::quat(glm::quat_cast(axes));
    return true;
}

bool composeLocal(glm::mat4& local, const ModelNodeAsset& source,
    const SampledNode& first, const SampledNode& second, float blend) {
    local = source.localTransform;
    const auto restTranslation = source.sourceRestTrs ? source.sourceRestTrs->translation : glm::vec3(local[3]);
    const auto translation = glm::mix(first.translation.value_or(restTranslation),
        second.translation.value_or(restTranslation), blend);
    if (!first.rotation && !second.rotation && !first.scale && !second.scale) {
        // 平移通道可独立替换仿射矩阵平移列，保留源的线性部分及未动画节点的矩阵。
        if (first.translation || second.translation) local[3] = glm::vec4(translation, local[3].w);
        return true;
    }

    ModelNodeTrs rest;
    if (source.sourceRestTrs) {
        rest = *source.sourceRestTrs;
    } else if (!first.rotation || !second.rotation || !first.scale || !second.scale) {
        if (!readRestBasis(local, rest)) return false;
    }
    const auto a = unitRotation(glm::dquat(first.rotation.value_or(rest.rotation)));
    const auto b = unitRotation(glm::dquat(second.rotation.value_or(rest.rotation)));
    if (!a || !b) return false;
    const auto rotation = unitRotation(glm::slerp(*a, *b, double(blend)));
    if (!rotation) return false;
    const auto scale = glm::mix(first.scale.value_or(rest.scale), second.scale.value_or(rest.scale), blend);
    local = glm::scale(glm::translate(glm::mat4(1.f), translation) * glm::mat4_cast(glm::quat(*rotation)), scale);
    return true;
}

bool resolveMorphWeights(ModelNodePose& pose, const ModelAsset& asset, const ModelNodeAsset& source,
    const SampledNode& first, const SampledNode& second, float blend) {
    pose.morphWeights.resize(source.meshIndices.size());
    for (std::size_t i = 0; i < source.meshIndices.size(); ++i) {
        const auto mesh = source.meshIndices[i];
        if (mesh >= asset.meshes.size() || !asset.meshes[mesh]) return false;
        const auto& deformation = asset.meshes[mesh]->deformation;
        const auto count = deformation ? deformation->morphTargets.size() : 0;
        if ((source.morphWeightOverrides && source.morphWeightOverrides->size() != count) ||
            (!first.weights.empty() && first.weights.size() != count) ||
            (!second.weights.empty() && second.weights.size() != count)) return false;
        auto& weights = pose.morphWeights[i];
        weights.resize(count);
        for (std::size_t j = 0; j < count; ++j) {
            const auto rest = source.morphWeightOverrides ? (*source.morphWeightOverrides)[j] : deformation->morphTargets[j].defaultWeight;
            const auto left = first.weights.empty() ? rest : first.weights[j];
            const auto right = second.weights.empty() ? rest : second.weights[j];
            weights[j] = static_cast<float>(glm::mix(double(left), double(right), double(blend)));
            if (!std::isfinite(weights[j])) return false;
        }
    }
    return true;
}

bool finite(const glm::mat4& value) {
    for (glm::length_t column = 0; column < 4; ++column)
        for (glm::length_t row = 0; row < 4; ++row)
            if (!std::isfinite(value[column][row])) return false;
    return true;
}
}

std::optional<ModelPose> sampleModelPose(const ModelAsset& asset, const ModelPoseSample& sample) {
    if (!std::isfinite(sample.blend) || sample.blend < 0.f || sample.blend > 1.f) return {};
    const bool mixing = sample.blend > 0.f && sample.blend < 1.f;
    std::vector<SampledNode> first;
    std::vector<SampledNode> second;
    if (!sampleClip(asset, sample.blend == 1.f ? sample.second : sample.first, first) ||
        (mixing && !sampleClip(asset, sample.second, second))) return {};

    ModelPose pose;
    pose.nodes.resize(asset.nodes.size());
    const SampledNode rest;
    for (ModelNodeIndex i = 0; i < pose.nodes.size(); ++i) {
        const auto& node = asset.nodes[i];
        if (!node || node->index != i || (node->parentIndex != noModelNode && node->parentIndex >= i)) return {};
        const auto& a = first.empty() ? rest : first[i];
        const auto& b = mixing ? (second.empty() ? rest : second[i]) : a;
        auto& result = pose.nodes[i];
        const auto blend = mixing ? sample.blend : 0.f;
        if (!composeLocal(result.local, *node, a, b, blend) ||
            !resolveMorphWeights(result, asset, *node, a, b, blend) || !finite(result.local)) return {};
        result.model = node->parentIndex == noModelNode ? result.local : pose.nodes[node->parentIndex].model * result.local;
        if (!finite(result.model)) return {};
    }
    return pose;
}

NAMESPACE_END
