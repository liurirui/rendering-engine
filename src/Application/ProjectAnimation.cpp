#include "ProjectAnimation.h"
#include "ProjectText.h"

#include <Assets/AssetTypes.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

NAMESPACE_START

namespace {
using namespace project_text;

bool sameConfiguration(const ModelPlaybackState& current, const ModelPlaybackState& expected) {
    // 自然计时及非循环片段结束不会产生另一条命令。连续重做时不会再等待中间的播放过程，
    // 因而只能核对不随时钟变化的配置。目标时间和播放开关从命令快照恢复。
    const auto matches = [](const auto& a, const auto& b) {
        if (!a || !b) return bool(a) == bool(b);
        return a->clip == b->clip;
    };
    return matches(current.sample.first, expected.sample.first) && matches(current.sample.second, expected.sample.second) &&
        current.sample.blend == expected.sample.blend && current.rate == expected.rate &&
        current.looping == expected.looping &&
        current.morphOverrides == expected.morphOverrides;
}

bool validTimes(const ModelAsset& model, const ModelPlaybackState& value) {
    const auto valid = [&](const std::optional<ModelClipSample>& clip) {
        return !clip || (clip->clip < model.animations.size() && clip->seconds >= 0. &&
            clip->seconds <= model.animations[clip->clip].durationSeconds && std::isfinite(clip->seconds));
    };
    return valid(value.sample.first) && valid(value.sample.second);
}

struct PlaybackCommand final : EditCommand {
    SceneNode::Id root;
    ModelPlaybackState before, after;
    PlaybackCommand(SceneNode::Id id, const ModelPlaybackState& from, ModelPlaybackState to)
        : root(id), before(from), after(std::move(to)) {}

    bool change(Scene& scene, const ModelPlaybackState& expected, const ModelPlaybackState& next) {
        const auto* playback = scene.modelPlayback(root);
        return playback && sameConfiguration(playback->state(), expected) && scene.setModelPlayback(root, next);
    }
    bool apply(Scene& scene) override { return change(scene, before, after); }
    bool revert(Scene& scene) override { return change(scene, after, before); }
};

// 片段和形变只在完全相同的导入版本内恢复。名字及同名次序消歧，挂接归属用来源节点路径。
struct Bindings {
    std::vector<std::string> clips;
    std::map<std::string, ModelMorphKey> targets;
    std::map<ModelMorphKey, std::string> names;

    explicit Bindings(const ModelAsset& asset) {
        const auto field = [](const std::string& name) { return std::to_string(name.size()) + ":" + name; };
        std::map<std::string, std::size_t> occurrences;
        for (const auto& clip : asset.animations) {
            const auto key = "clip/" + field(clip.name) + "/" + std::to_string(occurrences[clip.name]++);
            check(validId(key));
            clips.push_back(key);
        }
        for (const auto& node : asset.nodes) {
            for (std::size_t slot = 0; slot < node->meshIndices.size(); ++slot) {
                const auto& mesh = *asset.meshes.at(node->meshIndices[slot]);
                if (!mesh.deformation) continue;
                occurrences.clear();
                const auto prefix = "morph/" + field(node->sourceNodePath) + "/" + std::to_string(slot) + "/";
                const auto& shapes = mesh.deformation->morphTargets;
                for (std::size_t i = 0; i < shapes.size(); ++i) {
                    const auto& name = shapes[i].name;
                    const auto key = prefix + field(name) + "/" + std::to_string(occurrences[name]++);
                    const ModelMorphKey address{node->index, slot, i};
                    check(validId(key) && targets.emplace(key, address).second && names.emplace(address, key).second);
                }
            }
        }
    }

    std::optional<ModelClipSample> readClip(std::istream& in) const {
        const auto key = quotedId(in);
        if (key == "rest") return {};
        const auto it = std::find(clips.begin(), clips.end(), key);
        check(it != clips.end());
        return ModelClipSample{static_cast<std::size_t>(it - clips.begin()), number<double>(in)};
    }
};

bool flag(std::istream& in) {
    const auto value = number<unsigned>(in);
    check(value <= 1);
    return value != 0;
}
}

bool editPlayback(EditHistory& history, Scene& scene, SceneNode::Id root, ModelPlaybackState state) {
    const auto* playback = scene.modelPlayback(root);
    if (!playback || history.previewing() || scene.modelPlaybackRootId(root) != root ||
        !validTimes(playback->asset(), state)) return false;
    const auto& before = playback->state();
    const auto time = [](const auto& clip) { return clip ? clip->seconds : 0.; };
    if (sameConfiguration(before, state) && before.playing == state.playing &&
        time(before.sample.first) == time(state.sample.first) && time(before.sample.second) == time(state.sample.second))
        return true;
    return history.execute(scene, std::make_unique<PlaybackCommand>(root, before, std::move(state)));
}

bool PlaybackPreview::update(SceneNode::Id root, const ModelPlaybackState& state) {
    const auto* player = scene_.modelPlayback(root);
    if (!player || scene_.modelPlaybackRootId(root) != root || !validTimes(player->asset(), state) ||
        (active() && root != root_)) {
        if (active()) finish(false);
        return false;
    }
    if (!active()) {
        auto original = scene_.preparePlayback(root);
        if (!original || !history_.beginPreview()) return false;
        original_ = std::move(original);
        root_ = root;
    }
    if (scene_.setModelPlayback(root, state)) return true;
    finish(false);
    return false;
}

bool PlaybackPreview::finish(bool commit) {
    if (!active()) return false;
    const auto* player = scene_.modelPlayback(root_);
    // 恢复先前准备的播放器，撤销分支直到真正执行命令时才改变。
    ModelPlaybackState current;
    if (player && commit) current = player->state();
    const bool restored = scene_.publishPlayback(std::move(*original_));
    original_.reset();
    history_.endPreview();
    return restored && (!commit || editPlayback(history_, scene_, root_, std::move(current)));
}

void ProjectAnimation::bind(Scene& scene, const std::string& instance, SceneNode::Id root) {
    if (scene.modelPlaybackRootId(root) == root && root) check(roots_.emplace(instance, root).second);
}

void ProjectAnimation::write(std::ostream& out, const Scene& scene) const {
    out << "animation 1 " << roots_.size() << '\n' << std::setprecision(std::numeric_limits<double>::max_digits10);
    for (const auto& [id, root] : roots_) {
        const auto& player = *scene.modelPlayback(root);
        const auto& model = player.asset();
        const Bindings keys(model);
        const auto& state = player.state();
        out << "player " << std::quoted(id) << ' ' << std::quoted(model.version.projectSourceVersion)
            << ' ' << model.version.content;
        const auto writeClip = [&](const std::optional<ModelClipSample>& clip) {
            if (clip) out << ' ' << std::quoted(keys.clips.at(clip->clip)) << ' ' << clip->seconds;
            else out << " \"rest\"";
        };
        writeClip(state.sample.first);
        writeClip(state.sample.second);
        out << ' ' << state.sample.blend << ' ' << state.rate << ' ' << state.playing << ' ' << state.looping
            << ' ' << state.morphOverrides.size() << '\n';
        for (const auto& [key, weight] : state.morphOverrides)
            out << "weight " << std::quoted(keys.names.at(key)) << ' ' << weight << '\n';
    }
}

void ProjectAnimation::read(std::istream& in, Scene& scene, bool present) {
    if (present) {
        expect(in, "animation");
        check(number(in) == 1 && number(in) == roots_.size());
    }
    std::set<std::string> seen;
    for (const auto& [id, original] : roots_) {
        ModelPlaybackState state;
        auto root = original;
        if (present) {
            expect(in, "player");
            const auto instance = quotedId(in);
            check(seen.insert(instance).second);
            root = roots_.at(instance);
            const auto& asset = scene.modelPlayback(root)->asset();
            check(quotedId(in) == asset.version.projectSourceVersion && number<std::uint64_t>(in) == asset.version.content);
            const Bindings keys(asset);
            state.sample.first = keys.readClip(in);
            state.sample.second = keys.readClip(in);
            state.sample.blend = number<float>(in);
            state.rate = number<double>(in);
            state.playing = flag(in);
            state.looping = flag(in);
            check(validTimes(asset, state));
            const auto count = number(in);
            check(count <= keys.targets.size());
            for (std::size_t i = 0; i < count; ++i) {
                expect(in, "weight");
                const auto key = keys.targets.at(quotedId(in));
                check(state.morphOverrides.emplace(key, number<float>(in)).second);
            }
        }
        auto prepared = scene.preparePlayback(root, std::move(state));
        check(prepared.has_value());
        pending_.push_back(std::move(*prepared));
    }
}

void ProjectAnimation::publish(Scene& scene) {
    // 在同一次同步读入期间只可能改挂完整实例，灯雾发布不替换已核对的模型根。
    for (auto& candidate : pending_) check(scene.publishPlayback(std::move(candidate)));
}

NAMESPACE_END
