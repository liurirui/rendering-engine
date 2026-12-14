#pragma once

#include "EditHistory.h"
#include <Renderer/RenderFrameOptions.h>
#include <iosfwd>

NAMESPACE_START

// 只接管可存档的效果字段。宿主持有帧选项，设备、采样、时钟及诊断始终由宿主控制。
class ProjectEffects {
public:
    ProjectEffects(const ProjectEffects&) = delete;
    // 发布新场景并设置预设值后调用一次，帧选项必须覆盖文档的编辑期。
    void bind(RenderFrameOptions& options);
    bool bound() const { return options_ != nullptr; }
    const RenderFrameOptions* current() const { return options_; }
    // 从草稿读取白名单字段。拖动期间可多次更新，取消不消耗重做。
    bool edit(const RenderFrameOptions& draft, bool preview = false);
    // 即时面板也会改宿主参数，只把属于项目的差异交给编辑命令。
    bool acceptPanel(const RenderFrameOptions& before, bool preview, bool cancel);
    bool active() const { return before_.has_value(); }
    bool finish(bool commit);
    static void copySettings(RenderFrameOptions& destination, const RenderFrameOptions& source);

private:
    friend class ProjectDocument;
    friend class ProjectLighting;
    ProjectEffects(Scene& scene, EditHistory& history) : scene_(scene), history_(history) {}
    struct Command;
    std::unique_ptr<EditCommand> enableFogCommand();
    using State = std::optional<RenderFrameOptions>;
    State read(std::istream& in, bool present) const;
    void write(std::ostream& out) const;
    void publish(State next);

    Scene& scene_;
    EditHistory& history_;
    RenderFrameOptions* options_ = nullptr;
    State initial_, loaded_, before_;
};

NAMESPACE_END
