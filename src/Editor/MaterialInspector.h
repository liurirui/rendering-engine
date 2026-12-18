#pragma once

#include <Application/MaterialTextures.h>
#include <Application/WorkbenchSelection.h>
#include <Application/WorkbenchInput.h>

namespace realtimerenderingengine {

// 仅保存控件状态。宿主提供当前场景和文档历史，返回 true 时下一帧需重置运动历史。
class MaterialInspector {
public:
    const std::string& status() const { return status_; }
    bool drawHistory(Scene& scene, EditHistory& history);
    bool applyHistory(Scene& scene, EditHistory& history, bool undo);
    bool draw(Scene& scene, Mesh& mesh, EditHistory& history, bool scenePresented,
        MaterialTextures* textures = nullptr, MaterialPreview* preview = nullptr);
    bool draw(Scene& scene, const MeshTarget& slot, EditHistory& history, bool scenePresented,
        MaterialTextures* textures = nullptr, MaterialPreview* preview = nullptr);
    void settlePreview(MaterialPreview& preview, const WorkbenchInput& input, bool validView);
    bool drawBatch(Scene& scene, const WorkbenchSelection& selection, MaterialPreview& preview);

private:
    bool previewValue(MaterialPreview& preview, const std::vector<MaterialTarget>& targets,
        std::string_view id, const MaterialValue& value);
    bool pressed_ = false;
    bool suppress_ = false;
    unsigned picker_ = 0;
    MaterialScope scope_ = MaterialScope::Instance;
    int lastActiveFrame_ = -1;
    std::string activeId_;
    std::string status_;
};

} // 命名空间 realtimerenderingengine 结束
