#include "ProjectNodes.h"
#include "ProjectText.h"

#include <cmath>
#include <limits>
#include <set>

NAMESPACE_START
namespace {
using namespace project_text;

// 重名兄弟以来源中同名对象的出现次序消歧，不依赖当前的显示下标。
std::string nodeKey(const std::string& parent, const std::string& name, std::size_t occurrence) {
    return parent + "/" + std::to_string(name.size()) + ":" + name + "/" + std::to_string(occurrence);
}

void appendNode(ProjectNodes::Bindings& result, const SceneNode& node, const std::string& key, SceneNode::Id parent) {
    check(validId(key));
    result.push_back({key, node.getId(), parent, node.getTransform().GetSourceLocalMatrix(), NodeTransform(node)});
    std::map<std::string, std::size_t> occurrence;
    for (const auto& child : node.getChildren()) {
        const auto& name = child->GetName();
        appendNode(result, *child, nodeKey(key, name, occurrence[name]++), node.getId());
    }
}

void writeVector(std::ostream& out, glm::vec3 v) {
    out << ' ' << v.x << ' ' << v.y << ' ' << v.z;
}

glm::vec3 readVector(std::istream& in) {
    return {number<float>(in), number<float>(in), number<float>(in)};
}
}

ProjectNodes::Bindings ProjectNodes::preset(const Scene& scene) {
    Bindings result;
    std::map<std::string, std::size_t> occurrence;
    for (const auto& root : scene.getRootChildren()) {
        // 灯体网格的变换和显隐也由灯雾段唯一持有。
        if (root->getLight() || root->getFogMedium()) continue;
        const auto& name = root->GetName();
        appendNode(result, *root, nodeKey("preset", name, occurrence[name]++), 0);
    }
    return result;
}

ProjectNodes::Bindings ProjectNodes::model(const SceneNode& root, const std::string& instance) try {
    Bindings result;
    // 根节点名称虽不在根键内，但仍是既有材质槽键的一部分。
    check(root.GetName().empty() || validId(root.GetName()));
    appendNode(result, root, "instance/" + instance, 0);
    return result;
} catch (const std::invalid_argument&) {
    // 正常模型至少有一个根。无法登记的来源不进入场景，也不抛出到异步导入的主循环。
    return {};
}

void ProjectNodes::bind(Scene& scene, const Bindings& bindings) {
    for (const auto& binding : bindings) {
        auto* node = scene.findNode(binding.runtime);
        check(node && node->getParent() && !node->getLight() && !node->getFogMedium());
        const auto* parent = node->getParent();
        check((parent->getParent() ? parent->getId() : 0) == binding.parent);
        check(node->getTransform().GetSourceLocalMatrix() == binding.source);
        check(registered_.insert(binding.runtime).second);
        check(entries_.emplace(binding.key, Entry{node, binding.initial}).second);
    }
}

void ProjectNodes::write(std::ostream& out) const {
    out << "nodes 1 " << entries_.size() << '\n' << std::setprecision(std::numeric_limits<float>::max_digits10);
    for (const auto& [key, entry] : entries_) {
        const NodeTransform state(*entry.node);
        check(state.valid());
        out << "node " << std::quoted(key) << ' ' << state.visible;
        writeVector(out, state.position);
        writeVector(out, state.rotation);
        writeVector(out, state.scale);
        // B 按列写入，与 E 分开。getLocalMatrix 可能含当前动画采样，不能代替来源矩阵。
        const auto& source = entry.node->getTransform().GetSourceLocalMatrix();
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r) out << ' ' << source[c][r];
        out << '\n';
    }
}

void ProjectNodes::read(std::istream& in, bool present) {
    // v1 至 v3 不含此段，恢复登记时的节点默认值。
    if (!present) return;
    expect(in, "nodes");
    check(number(in) == 1 && number(in) == entries_.size());
    std::set<std::string> seen;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        expect(in, "node");
        const auto key = quotedId(in);
        const auto found = entries_.find(key);
        check(found != entries_.end() && seen.insert(key).second);
        auto& entry = found->second;
        const auto visible = number<unsigned>(in);
        check(visible <= 1);
        entry.edit.visible = visible != 0;
        entry.edit.position = readVector(in);
        entry.edit.rotation = readVector(in);
        entry.edit.scale = readVector(in);
        check(entry.edit.valid());
        // 导入层属于来源模型或预设。变化时拒绝误配，不能用项目数据改写共享模型。
        const auto& source = entry.node->getTransform().GetSourceLocalMatrix();
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r) {
                const auto value = number<float>(in);
                check(std::isfinite(value) && value == source[c][r]);
            }
    }
}

void ProjectNodes::publish() const {
    for (const auto& [key, entry] : entries_) {
        entry.edit.write(*entry.node);
        if (!entry.node->getParent()->getParent()) entry.node->markMotionDiscontinuity();
    }
}

NAMESPACE_END
