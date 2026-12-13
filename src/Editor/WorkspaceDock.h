#pragma once

#include <Application/Workspace.h>
#include <optional>

namespace realtimerenderingengine {

// 每帧借用布局。拖放只提交一次，所有区域画完后再改标签数组。
class WorkspaceDock {
public:
    WorkspaceDock(Workspace& workspace, const WorkspaceLayout& layout) : workspace_(workspace), layout_(layout) {}

    WorkspaceRect split(DockRegion region, WorkspaceRect rect);
    void tabs(DockRegion region);
    void finish();

private:
    struct Move {
        WorkspacePanel panel;
        DockRegion region;
        std::size_t position;
    };
    void dropTarget(DockRegion region, std::size_t position, bool insert);
    void emptyTarget(DockRegion region, WorkspaceRect rect);
    void tabMenu(WorkspacePanel panel, DockRegion region);

    Workspace& workspace_;
    const WorkspaceLayout& layout_;
    std::optional<Move> move_;
};

}
