#pragma once

#include <Application/MeshEditing.h>
#include <Application/WorkbenchSelection.h>
#include <cstdint>
#include <optional>
#include <string>

namespace realtimerenderingengine {

// 只保存控件状态与弱目标。宿主管理当前槽及绝对面号，选面本身不写入历史。
class MeshInspector {
public:
    // 只定位到用户指定的子树槽位。选择过程中不创建材质实例，也不改变共享绑定。
    std::optional<SelectionItem> drawSlots(const Scene& scene, const SceneNode& root, bool canSelect);
    // 仅当命令已发布时返回 true。切换 LOD 成功后清除原级别的选面。
    bool draw(Scene& scene, Mesh& mesh, EditHistory& history, AssetManager& assets,
        std::optional<std::uint32_t>& face);
    bool draw(Scene& scene, const MeshTarget& slot, EditHistory& history, AssetManager& assets,
        std::optional<std::uint32_t>& face);

private:
    std::uint64_t slotScene_ = 0;
    SceneNode::Id slotRoot_ = 0;
    std::size_t slotPage_ = 0;
    char slotFilter_[128]{};
    std::optional<MeshTarget> target_;
    std::optional<MeshEditScope> scope_;
    std::string status_;
};

} // 命名空间 realtimerenderingengine 结束
