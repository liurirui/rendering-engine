#pragma once

#include <Scene/Scene.h>
#include <algorithm>

NAMESPACE_START

// 命令只在本场景内保存插入位置。对象离场后，异步模型仍可能追加到根末尾。
class ProjectRootOrder {
public:
    bool remember(const Scene& scene, const SceneNode& node) {
        const auto& roots = scene.getRootChildren();
        const auto it = std::find_if(roots.begin(), roots.end(), [&](const auto& item) { return item.get() == &node; });
        if (it == roots.end()) return false;
        index_ = static_cast<std::size_t>(it - roots.begin());
        next_ = *index_ + 1 < roots.size() ? roots[*index_ + 1]->getId() : 0;
        return true;
    }

    // 挂回前解析。已有后继必须仍在根下；原末项插到后来追加的对象之前。
    bool resolve(const Scene& scene, SceneNode*& before) const {
        const auto& roots = scene.getRootChildren();
        before = nullptr;
        if (!index_) return true;
        if (next_) {
            before = scene.findNode(next_);
            return before && before->getParent() && !before->getParent()->getParent();
        }
        if (*index_ > roots.size()) return false;
        if (*index_ < roots.size()) before = roots[*index_].get();
        return true;
    }

private:
    std::optional<std::size_t> index_;
    SceneNode::Id next_ = 0;
};

NAMESPACE_END
