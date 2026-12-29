#pragma once

#include "Workspace.h"
#include <Scene/Scene.h>

namespace realtimerenderingengine {

// 同一节点最多一项。槽号用于材质与选面，节点变换仍作用于整棵子树。
struct SelectionItem {
    SceneNode::Id node = 0;
    std::optional<Mesh::SlotId> slot;
    bool operator==(const SelectionItem& other) const { return node == other.node && slot == other.slot; }
    Mesh* mesh(const Scene& scene) const;
    // 仅用于整体平移、旋转和缩放。材质、选面与显隐始终使用原节点和槽。
    SceneNode* transformNode(const Scene& scene) const;
};

// 层级、材质和选面保留精确目标。视口对象模式将导入模型作为整体。
enum class SelectionScope { Exact, Object };

class WorkbenchSelection {
public:
    using Id = SceneNode::Id;
    std::uint64_t sceneId() const { return scene_; }
    SelectionItem primary() const { return items_.empty() ? SelectionItem{} : items_.back(); }
    const std::vector<SelectionItem>& items() const { return items_; }
    bool contains(Id id) const;
    // 只清空视口和层级的选区。检查器锁定独立于选区。
    void clear() {
        items_.clear();
        anchor_ = 0;
    }
    void sync(const Scene& scene);
    void choose(const Scene& scene, SelectionItem item, bool toggle = false, bool range = false,
        SelectionScope scope = SelectionScope::Exact);
    // 起止点均为逻辑窗口坐标，用上一成功呈现的稳定投影。只取框内的可见节点中心。
    void box(const Scene& scene, const PresentedViewport& view, glm::vec2 a, glm::vec2 b, bool toggle, bool add,
        SelectionScope scope = SelectionScope::Exact);
    void toggleLock() { locked_ = locked_.node ? SelectionItem{} : primary(); }
    SelectionItem locked() const { return locked_; }
    // 调用方先同步世界矩阵。聚焦保留相机朝向，并同时满足水平和垂直视场角。
    Bounds bounds(const Scene& scene) const;
    bool focus(const Scene& scene, Camera& camera, float aspect) const;

private:
    void include(SelectionItem item, bool toggle);
    std::uint64_t scene_ = 0;
    Id anchor_ = 0;
    std::vector<SelectionItem> items_;
    SelectionItem locked_;
};

}
