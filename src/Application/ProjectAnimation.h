#pragma once

#include "EditHistory.h"
#include <Scene/Scene.h>
#include <iosfwd>
#include <map>

NAMESPACE_START

// 只有用户提交的更改进入历史。完全相同的配置视为成功的空操作。
bool editPlayback(EditHistory& history, Scene& scene, SceneNode::Id root, ModelPlaybackState state);

class PlaybackPreview {
public:
    PlaybackPreview(Scene& scene, EditHistory& history) : scene_(scene), history_(history) {}
    bool active() const { return original_.has_value(); }
    SceneNode::Id root() const { return active() ? root_ : 0; }
    bool update(SceneNode::Id root, const ModelPlaybackState& state);
    bool finish(bool commit);

private:
    Scene& scene_;
    EditHistory& history_;
    SceneNode::Id root_ = 0;
    std::optional<Scene::PreparedPlayback> original_;
};

class ProjectAnimation {
public:
    // 按文档实例标识注册实际持有播放器的根，静态模型和组跳过。
    void bind(Scene& scene, const std::string& instance, SceneNode::Id root);
    void write(std::ostream& out, const Scene& scene) const;
    void read(std::istream& in, Scene& scene, bool present);
    void publish(Scene& scene);

private:
    std::map<std::string, SceneNode::Id> roots_;
    std::vector<Scene::PreparedPlayback> pending_;
};

NAMESPACE_END
