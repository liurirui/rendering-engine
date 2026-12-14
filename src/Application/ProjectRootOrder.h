#pragma once

#include <Scene/Scene.h>
#include <algorithm>

NAMESPACE_START

// 命令只在本场景内保存插入位置。对象离场后，异步模型仍可能追加到场景根末尾。
class ProjectRootOrder {
public:
    bool remember(const SceneNode& node) {
        if (!node.getParent()) return false;
        const auto& siblings = node.getParent()->getChildren();
        const auto it = std::find_if(siblings.begin(), siblings.end(), [&](const auto& item) { return item.get() == &node; });
        if (it == siblings.end()) return false;
        index_ = static_cast<std::size_t>(it - siblings.begin());
        next_ = *index_ + 1 < siblings.size() ? siblings[*index_ + 1]->getId() : 0;
        return true;
    }

    // 挂回前解析。已有后继必须仍在同一父节点下；原末项插到后来追加的对象之前。
    bool resolve(const Scene& scene, SceneNode*& before, const SceneNode* parent = nullptr) const {
        const auto& siblings = parent ? parent->getChildren() : scene.getRootChildren();
        before = nullptr;
        if (!index_) return true;
        if (next_) {
            before = scene.findNode(next_);
            if (!before || !before->getParent()) return false;
            return parent ? before->getParent() == parent : !before->getParent()->getParent();
        }
        if (*index_ > siblings.size()) return false;
        if (*index_ < siblings.size()) before = siblings[*index_].get();
        return true;
    }

private:
    std::optional<std::size_t> index_;
    SceneNode::Id next_ = 0;
};

NAMESPACE_END
