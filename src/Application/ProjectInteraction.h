#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace realtimerenderingengine {

enum class ProjectActionKind {
    Save, Open, SelectScene, Close, SaveBeforeLeaving, Discard, Cancel
};

// value 是 UTF-8 项目路径或稳定场景 ID。场景世代由发起动作的工作台提供。
struct ProjectAction {
    ProjectActionKind kind;
    std::uint64_t generation;
    std::string value;
};

struct ProjectSceneChoice {
    std::string_view id;
    std::string_view label;
    std::string_view hint;
    bool featured = false;
};

// 宿主构造当前帧的文档状态，Editor 仅写入用户动作。
struct ProjectInteraction {
    std::uint64_t generation;
    const std::vector<ProjectSceneChoice>& scenes;
    std::string_view sceneId;
    std::string title;
    std::string_view status;
    bool confirmLeave = false;
    bool chooseSavePath = false;
    bool canSave = false;
    std::optional<ProjectAction> action;
    // 只读失败信息，重试仍走带当前场景世代的打开请求。
    std::string missingUri;
    std::string retryPath;
    // 当前场景的可选展示对象。按场景内 ID 查询，不跨项目保留节点。
    std::uint64_t subject = 0;
};

}
