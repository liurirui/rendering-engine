#pragma once

#include "ProjectMaterials.h"
#include "ProjectLighting.h"
#include "ProjectTransforms.h"
#include <map>
#include <memory>
#include <optional>
#include <string_view>

NAMESPACE_START

// 宿主持有一个场景的文档。构造时记录预设网格，后续模型通过 attachModel 获得持久实例 ID。
// 所有操作均在设备线程串行执行。读写文件前宿主须停止编辑，等待模型和单图请求完成。
class ProjectDocument {
public:
    using NodeEditState = NodeTransform;

    struct PresetModel {
        std::shared_ptr<const ModelAsset> asset;
        std::string persistentId;
    };
    // 预设模型属于初始保存基线。同一预设跨进程应提供同一份 32 字符小写十六进制 ID。
    ProjectDocument(Scene& scene, AssetManager& assets, std::string preset, std::optional<PresetModel> initialModel = {});
    ProjectDocument(const ProjectDocument&) = delete;
    ProjectDocument& operator=(const ProjectDocument&) = delete;
    EditHistory& history() { return history_; }
    MaterialPreview& materialPreview() { return materialPreview_; }
    ProjectTransforms& transforms() { return transforms_; }
    bool previewing() const { return history_.previewing(); }
    ProjectLighting& lighting() { return lighting_; }
    bool attachModel(const ModelAsset& model);
    SceneNode::Id modelInstanceNode(std::string_view persistentId) const;
    bool hasUnsavedChanges() const { return previewing() || !history_.atSavePoint() || modelInstancesModified_ || hasUnstoredSceneEdits(); }
    bool hasUnstoredSceneEdits() const { return !unstoredNodes_.empty(); }
    // 仅登记的灯和雾支持保存变换和显隐，其余节点沿用原有保护。播放进度、临时 morph 和相机属于会话。
    void noteNodeEdit(const SceneNode& node, const NodeEditState& previous);
    // 供宿主先选择候选场景，完整验证仍由候选文档的 open 执行。
    static std::optional<std::string> filePreset(const std::filesystem::path& path);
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
    bool attachModel(const ModelAsset& model, std::string id);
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
    friend class ProjectTransforms;
    ProjectLighting lighting_;
    ProjectTransforms transforms_{*this, scene_};
    MaterialPreview materialPreview_{scene_, history_};
    bool modelInstancesModified_ = false;
    using UnstoredNodes = std::map<SceneNode::Id, NodeEditState>;
    static void trackUnstored(UnstoredNodes& values, SceneNode::Id id,
        const NodeEditState& previous, const NodeEditState& current);
    UnstoredNodes unstoredNodes_;
    std::string status_;
};

NAMESPACE_END
