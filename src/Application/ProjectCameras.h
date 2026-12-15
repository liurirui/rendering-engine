#pragma once

#include "EditHistory.h"
#include <Base/Camera.h>
#include <iosfwd>
#include <string>

NAMESPACE_START

// 文档持有可切换机位。活动视图仍由宿主控制器更新，切换只复制姿态，不替换运行时相机身份。
class ProjectCameras {
public:
    struct View {
        std::string id;
        Camera pose;
    };
    ProjectCameras(const ProjectCameras&) = delete;
    // 宿主在准备完预设并打开文件后绑定一次，相机须与文档同时存活。
    // 可选的第二机位只初始化新文档，不产生撤销记录。已有文件中的机位与活动姿态优先。
    void bind(Camera& camera, const Camera* secondView = nullptr);
    const std::vector<View>& views() const { return state_.views; }
    const std::string& active() const { return state_.active; }
    bool add();
    bool update();
    bool select(const std::string& id);

private:
    friend class ProjectDocument;
    ProjectCameras(Scene& scene, EditHistory& history) : scene_(scene), history_(history) {}
    struct State {
        std::vector<View> views;
        std::string active;
        Camera live;
    };
    struct Command;
    void write(std::ostream& out) const;
    State read(std::istream& in, bool present) const;
    void publish(State state);
    bool commit(State next);

    Scene& scene_;
    EditHistory& history_;
    Camera* camera_ = nullptr;
    State initial_, state_;
};

NAMESPACE_END
