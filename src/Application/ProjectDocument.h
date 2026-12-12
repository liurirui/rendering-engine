#pragma once

#include "ProjectMaterials.h"

NAMESPACE_START

// 宿主持有一个场景的文档。构造时记录预设网格，后续模型通过 attachModel 获得持久实例 ID。
// 所有操作均在设备线程串行执行。读写文件前宿主须停止编辑，等待模型和单图请求完成。
class ProjectDocument {
public:
    ProjectDocument(Scene& scene, AssetManager& assets, std::string preset);
    ProjectDocument(const ProjectDocument&) = delete;
    ProjectDocument& operator=(const ProjectDocument&) = delete;
    EditHistory& history() { return history_; }
    bool attachModel(const ModelAsset& model);
    bool save(const std::filesystem::path& path);
    // 支持空白预设重建，或对同一组已登记实例恢复。不会用相同文件名猜测不同实例的对应关系。
    bool open(const std::filesystem::path& path);
    const std::string& status() const { return status_; }

private:
    struct Instance {
        std::string id;
        ModelSource source;
        SceneNode::Id root;
        // 会话内不允许同名替代节点接管已登记对象的覆盖。
        std::vector<SceneNode::Id> nodes;
    };
    bool read(const std::string& bytes, bool validateOnly);
    // 网格段与材质段使用完全相同的对象槽集合。
    std::map<std::string, MeshTarget> meshSlots(const ProjectMaterials& section) const;
    bool bindModel(ProjectMaterials& section, const Instance& instance) const;
    Scene& scene_;
    AssetManager& assets_;
    std::string preset_;
    ProjectMaterials builtins_;
    bool valid_ = true;
    std::vector<Instance> instances_;
    EditHistory history_;
    std::string status_;
};

NAMESPACE_END
