#include "GltfAccessor.h"
#include <Base/Logger.h>
#include <set>
#include <tuple>

NAMESPACE_START

using namespace gltf;

namespace {
AnimationProperty animatedProperty(View path) {
    check(path.size() > 1 && path.front() == '"' && path.back() == '"');
    path = path.substr(1, path.size() - 2);
    if (matches(path, "translation")) return AnimationProperty::Translation;
    if (matches(path, "rotation")) return AnimationProperty::Rotation;
    if (matches(path, "scale")) return AnimationProperty::Scale;
    if (matches(path, "weights")) return AnimationProperty::MorphWeights;
    throw std::invalid_argument("Unsupported glTF animation target path");
}

AnimationInterpolation interpolationOf(View sampler) {
    const auto encoded = field(sampler, "interpolation");
    const auto name = encoded.empty() ? std::string("LINEAR") : jsonString(encoded);
    if (name == "STEP") return AnimationInterpolation::Step;
    if (name == "LINEAR") return AnimationInterpolation::Linear;
    if (name == "CUBICSPLINE") return AnimationInterpolation::CubicSpline;
    throw std::invalid_argument("Unsupported glTF animation interpolation");
}

std::size_t morphWeightCount(const ModelAsset& model, const ModelNodeAsset& node) {
    std::size_t count = 0;
    for (const auto index : node.meshIndices) {
        const auto& shape = model.meshes.at(index)->deformation;
        check(shape && !shape->morphTargets.empty() && (count == 0 || count == shape->morphTargets.size()));
        count = shape->morphTargets.size();
    }
    check(count != 0);
    return count;
}

ModelAnimationTrack readAnimationTrack(GltfAccessorReader& reader, const ModelAsset& model,
    const ModelNodeAsset& node, View sampler, AnimationProperty property, AnimationDecodeBudget& budget) {
    budget.charge(1, sizeof(ModelAnimationTrack));
    ModelAnimationTrack track;
    track.node = node.index;
    track.property = property;
    track.interpolation = interpolationOf(sampler);
    const bool weights = property == AnimationProperty::MorphWeights;
    const bool rotation = property == AnimationProperty::Rotation;
    track.components = weights ? morphWeightCount(model, node) : rotation ? 4 : 3;
    const auto inputCount = reader.elementCount(sampler, "input");
    const auto entriesPerKey = track.interpolation == AnimationInterpolation::CubicSpline ? 3u : 1u;
    check(inputCount > 0 && (entriesPerKey == 1 || inputCount >= 2));
    track.seconds = reader.readTrack<double>(sampler, "input", "\"SCALAR\"", inputCount, 1, false, budget);
    check(track.seconds.front() >= 0. && std::adjacent_find(track.seconds.begin(), track.seconds.end(),
        std::greater_equal<double>{}) == track.seconds.end(), "glTF animation times must be increasing and non-negative");

    // 权重轨每个键对每个目标各存一个标量，其他属性每键存一个向量。样条额外存入、出切线。
    const auto countFactor = weights ? track.components : 1;
    check(inputCount <= (std::numeric_limits<std::size_t>::max)() / entriesPerKey / countFactor);
    const auto outputCount = inputCount * entriesPerKey * countFactor;
    const View type = weights ? "\"SCALAR\"" : rotation ? "\"VEC4\"" : "\"VEC3\"";
    track.values = reader.readTrack<float>(sampler, "output", type, outputCount, weights ? 1 : track.components,
        weights || rotation, budget);
    return track;
}
}

bool GltfInput::readAnimations(ModelAsset& model) const {
    if (!hasAnimations) return true;
    try {
        auto& reader = *accessors_;
        AnimationDecodeBudget budget;
        const auto activeNodes = indexedGltfNodes(model, sourceNodes.size());
        for (const auto animation : array(field(reader.json(), "animations"))) {
            ModelAnimationClip clip;
            if (const auto name = field(animation, "name"); !name.empty()) clip.name = jsonString(name);
            const auto samplers = array(field(animation, "samplers"));
            std::set<std::pair<ModelNodeIndex, AnimationProperty>> used;
            for (const auto channel : array(field(animation, "channels"))) {
                const auto target = field(channel, "target");
                const auto targetIndex = indexField(target, "node", activeNodes.size());
                if (!targetIndex) {
                    if (!field(target, "extensions").empty())
                        Logger::Warn("Unsupported glTF animation target extension. path=" + model.sourcePath);
                    continue;
                }
                const auto* node = activeNodes[*targetIndex];
                if (!node) continue;
                check(bool(node->sourceRestTrs), "Animated glTF node must use TRS instead of matrix");
                const auto property = animatedProperty(field(target, "path"));
                check(used.emplace(node->index, property).second);
                const auto sampler = indexField(channel, "sampler", samplers.size());
                check(bool(sampler));
                auto track = readAnimationTrack(reader, model, *node, samplers[*sampler], property, budget);
                clip.durationSeconds = (std::max)(clip.durationSeconds, track.seconds.back());
                clip.tracks.push_back(std::move(track));
            }
            if (!clip.tracks.empty()) {
                budget.charge(1, sizeof(ModelAnimationClip));
                budget.charge(clip.name.size(), sizeof(char));
                model.animations.push_back(std::move(clip));
            }
        }
        return true;
    } catch (const std::invalid_argument& error) {
        Logger::Error("Cannot import glTF animation. path=" + model.sourcePath + ", reason=" + error.what());
        return false;
    }
}

NAMESPACE_END
