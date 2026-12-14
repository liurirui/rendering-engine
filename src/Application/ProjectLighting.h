#pragma once

#include "EditHistory.h"
#include <Scene/Scene.h>
#include <utility>
#include <iosfwd>

NAMESPACE_START

struct RenderFrameOptions;
class ProjectEffects;
// 新增或重开有局部雾的项目时使用。若全局雾原本关闭，不能带入默认全局消光。
void enableLocalFog(RenderFrameOptions& options);

// 文档只登记预设根下的灯、雾和通过此入口新建的独立节点，不推断导入模型的子树。
struct LightingState {
    glm::vec3 position{}, rotation{}, scale{1.f};
    bool visible = true;
    std::optional<SceneLight> light;
    std::optional<FogMedium> fog;

    static LightingState capture(const SceneNode& node);
    void preview(SceneNode& node) const;
    bool valid() const;
    bool operator==(const LightingState& other) const;
};

class ProjectLighting {
public:
    ProjectLighting(const ProjectLighting&) = delete;
    bool owns(SceneNode::Id id) const;
    // 建立或复制独立灯和雾。复制不复制灯体网格、材质或子树。
    SceneNode::Id add(const LightingState& value);
    bool remove(SceneNode::Id id);
    // 鼠标拖动只更新预览。释放后提交一个命令，取消时保留原有重做分支。
    bool preview(SceneNode::Id id, const LightingState& next);
    bool previewing() const { return preview_.has_value(); }
    bool finishPreview(bool commit);
    // 提交时目标仍须等于 before。连续手势可用非零且唯一的手势编号合并。
    bool edit(SceneNode::Id id, const LightingState& before,
        const LightingState& after, std::uint64_t gesture = 0);

private:
    friend class ProjectDocument;
    ProjectLighting(Scene& scene, EditHistory& history, ProjectEffects& effects);
    struct Target;
    struct Command;
    struct Candidate {
        std::vector<std::shared_ptr<Target>> targets;
        std::vector<std::optional<LightingState>> values;
    };
    void write(std::ostream& out) const;
    Candidate read(std::istream& in, bool version3) const;
    // 统一层级使用独立命名空间，预设灯名不能与普通节点路径混用。
    std::vector<std::pair<std::string, SceneNode::Id>> keys(const Candidate* candidate = nullptr) const;
    bool publish(Candidate& candidate, const Scene::Hierarchy& order);
    std::shared_ptr<Target> find(SceneNode::Id id) const;
    struct Preview {
        SceneNode::Id id;
        LightingState before, current;
    };
    std::optional<Preview> preview_;
    Scene& scene_;
    EditHistory& history_;
    ProjectEffects& effects_;
    std::vector<std::shared_ptr<Target>> targets_;
};

NAMESPACE_END
