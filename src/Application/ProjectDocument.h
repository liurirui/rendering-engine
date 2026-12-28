#pragma once

#include "ProjectMaterials.h"
#include "ProjectLighting.h"
#include "ProjectNodes.h"
#include "ProjectAnimation.h"
#include "ProjectCameras.h"
#include "ProjectEffects.h"
#include "ProjectParticles.h"
#include <map>
#include <memory>
#include <optional>
#include <string_view>

NAMESPACE_START

enum class AssetKind { Model, Material };
enum class AssetDropResult { Applied, WrongKind, Expired, Unchanged, Rejected };

// 拖放仅引用按下时已在场景中的资源。目标槽也在按下时固定，不能随检查器切换。
class AssetDrag {
public:
    static std::optional<AssetDrag> capture(const Scene& scene, const Mesh& source, AssetKind kind,
        const Mesh* destination);
    AssetKind kind() const { return kind_; }

private:
    friend class ProjectDocument;
    struct Slot {
        MaterialTarget target;
        std::uint64_t revision;
        Mesh* resolve(Scene& scene) const;
    };
    AssetDrag(Slot source, AssetKind kind) : source_(std::move(source)), kind_(kind) {}
    Slot source_;
    AssetKind kind_;
    std::weak_ptr<const ModelAsset> model_;
    std::optional<Slot> destination_;
};

// 宿主持有一个场景的文档。构造时记录预设网格，后续模型通过 attachModel 获得持久实例 ID。
// 所有操作均在设备线程串行执行。读写文件前宿主须停止编辑，等待模型和单图请求完成。
class ProjectDocument {
public:
    struct PresetModel {
        std::shared_ptr<const ModelAsset> asset;
        std::string persistentId;
    };
    // 预设模型属于初始保存基线。同一预设跨进程应提供同一份 32 字符小写十六进制 ID。
    ProjectDocument(Scene& scene, AssetManager& assets, std::string preset, std::optional<PresetModel> initialModel = {});
    ProjectDocument(const ProjectDocument&) = delete;
    ProjectDocument& operator=(const ProjectDocument&) = delete;
    EditHistory& history() { return history_; }
    PlaybackPreview& playbackPreview() { return playbackPreview_; }
    MaterialPreview& materialPreview() { return materialPreview_; }
    ProjectTransforms& transforms() { return transforms_; }
    bool previewing() const { return history_.previewing(); }
    const NodeEffect* nodeEffect(SceneNode::Id id) const;
    SceneNode::Id createEmitter(std::string name, glm::vec3 position, const ParticleEmitter& settings = {});
    bool editEmitter(SceneNode::Id id, const ParticleEmitter& settings);
    bool editWeather(SceneNode::Id id, const WeatherControls& controls);
    // 在时间推进或固定回放后调用一次，同时发布可见粒子和当前气象参数。
    Weather sampleParticles(double seconds, glm::vec3 eye = {});
    ProjectEffects& effects() { return effects_; }
    ProjectCameras& cameras() { return cameras_; }
    ProjectLighting& lighting() { return lighting_; }
    bool attachModel(const ModelAsset& model);
    // 命令式导入供工作台使用。attachModel 仍供构造基线和无交互宿主登记。
    SceneNode::Id addModel(const ModelAsset& model);
    SceneNode::Id createGroup(std::string name, WeatherKind weather = WeatherKind::None);
    Weather visibleWeather() const;
    // 操作单位为完整组或模型实例。只覆盖部分来源层级时拒绝，不能截断骨架和材质绑定。
    bool isObjectRoot(SceneNode::Id id) const;
    SceneNode::Id duplicateObject(SceneNode::Id id);
    bool removeObject(SceneNode::Id id);
    enum class Keep { World, Local };
    // 零为场景根。父子同选只移动最高层节点，保留选择中的相对层级。
    bool reparent(const std::vector<SceneNode::Id>& ids, SceneNode::Id parent, Keep keep);
    // 空目标表示场景。模型按原始层级和变换实例化，返回可供选中的运行时根节点。
    struct Drop {
        AssetDropResult result;
        SceneNode::Id root = 0;
    };
    Drop dropAsset(const AssetDrag& drag, Mesh* destination);
    SceneNode::Id modelInstanceNode(std::string_view persistentId) const;
    bool hasUnsavedChanges() const { return previewing() || !history_.atSavePoint() || modelInstancesModified_ || hasUnstoredSceneEdits(); }
    bool hasUnstoredSceneEdits() const { return !unstoredNodes_.empty(); }
    // 供宿主先选择候选场景，完整验证仍由候选文档的 open 执行。
    static std::optional<std::string> filePreset(const std::filesystem::path& path);
    bool save(const std::filesystem::path& path);
    // 支持空白预设重建，或对同一组已登记实例恢复。不会用相同文件名猜测不同实例的对应关系。
    bool open(const std::filesystem::path& path);
    // 首个缺失来源的只读占位。恢复文件后必须重新验证整份项目，不能据此发布部分场景。
    struct MissingAsset {
        enum class Kind { Model, Image };
        Kind kind;
        std::string uri;
    };
    const std::optional<MissingAsset>& missingAsset() const { return missingAsset_; }
    const std::string& status() const { return status_; }

private:
    static constexpr std::size_t maxInstances = 4096;
    struct Instance {
        std::string id;
        ModelSource source;
        SceneNode::Id root;
        // 会话内不允许同名替代节点接管已登记对象的覆盖。
        ProjectNodes::Bindings nodes;
        Instance(std::string persistent, ModelSource origin, const SceneNode& node)
            : id(std::move(persistent)), source(std::move(origin)), root(node.getId()),
              nodes(ProjectNodes::model(node, id)) {}
        // 非空名称表示用户新建组，组没有模型来源。
        std::string group;
        NodeEffect effect;
    };
    class Reparent;
    class ObjectCommand;
    SceneNode::Id insertObject(std::unique_ptr<SceneNode> root, std::vector<Instance> instances,
        SceneNode::Id parent = 0);
    std::vector<Instance> subtreeInstances(const SceneNode& node) const;
    bool publishInstance(const Instance& instance, std::unique_ptr<SceneNode>& node);
    bool read(const std::string& bytes, bool validateOnly);
    bool attachModel(const ModelAsset& model, std::string id);
    // 网格段与材质段使用完全相同的对象槽集合。
    std::map<std::string, MeshTarget> meshSlots(const ProjectMaterials& section) const;
    bool bindModel(ProjectMaterials& section, const Instance& instance) const;
    Scene& scene_;
    AssetManager& assets_;
    std::string preset_;
    ProjectMaterials builtins_;
    ProjectNodes::Bindings presetNodes_;
    ProjectNodes nodeTable(const std::vector<Instance>& instances) const;
    bool valid_ = true;
    std::vector<Instance> instances_;
    EditHistory history_;
    friend class ProjectTransforms;
    class EffectChange;
    static bool withinParticleBudget(const std::vector<Instance>& instances);
    std::shared_ptr<Texture2D> weatherAtlas_;
    ProjectEffects effects_{scene_, history_};
    ProjectLighting lighting_;
    ProjectCameras cameras_{scene_, history_};
    ProjectTransforms transforms_{*this, scene_};
    PlaybackPreview playbackPreview_{scene_, history_};
    MaterialPreview materialPreview_{scene_, history_};
    bool modelInstancesModified_ = false;
    using UnstoredNodes = std::map<SceneNode::Id, NodeTransform>;
    static void trackUnstored(UnstoredNodes& values, SceneNode::Id id,
        const NodeTransform& previous, const NodeTransform& current);
    UnstoredNodes unstoredNodes_;
    std::optional<MissingAsset> missingAsset_;
    std::string status_;
};

NAMESPACE_END
