#pragma once

#include "ProjectTransforms.h"
#include <iosfwd>
#include <map>
#include <set>

NAMESPACE_START

// 节点来源在预设创建或实例化时登记。持久键是来源身份，不随工作台排序改变。
class ProjectNodes {
public:
    struct Binding {
        std::string key;
        SceneNode::Id runtime;
        SceneNode::Id parent; // 零表示场景根下的对象。
        glm::mat4 source;
        NodeTransform initial;
    };
    using Bindings = std::vector<Binding>;

    static Bindings preset(const Scene& scene);
    static Bindings model(const SceneNode& root, const std::string& instance);

    // 只在本次读写内借用已挂接节点。文件的全部段校验后，才能发布预先解析的值。
    void bind(Scene& scene, const Bindings& bindings);
    bool contains(SceneNode::Id id) const { return registered_.count(id) != 0; }
    using Keys = std::vector<std::pair<std::string, SceneNode::Id>>;
    void write(std::ostream& out, const Scene& scene, const Keys& lighting) const;
    Scene::Hierarchy readHierarchy(std::istream& in, bool present, const Keys& lighting) const;
    void read(std::istream& in, bool present);
    void publish() const;

private:
    struct Entry {
        SceneNode* node;
        NodeTransform edit;
    };
    std::map<std::string, Entry> entries_;
    std::set<SceneNode::Id> registered_;
    Scene::Hierarchy original_;
    std::set<SceneNode::Id> boundChildren_;
};

NAMESPACE_END
