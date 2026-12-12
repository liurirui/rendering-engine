#pragma once

#include <Application/MeshEditing.h>
#include <cstdint>
#include <optional>
#include <string>

namespace realtimerenderingengine {

// 只保存控件状态与弱目标。宿主管理当前槽及绝对面号，选面本身不写入历史。
class MeshInspector {
public:
    // 仅当命令已发布时返回 true。切换 LOD 成功后清除原级别的选面。
    bool draw(Scene& scene, Mesh& mesh, EditHistory& history, AssetManager& assets,
        std::optional<std::uint32_t>& face);

private:
    std::optional<MeshTarget> target_;
    std::optional<MeshEditScope> scope_;
    std::string status_;
};

} // 命名空间 realtimerenderingengine 结束
