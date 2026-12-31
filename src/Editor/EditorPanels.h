#pragma once

#include "EditorUI.h"

namespace realtimerenderingengine {

// 仅在一次界面绘制内借用宿主状态。会改变对象生命周期的命令执行后，按稳定标识重新取得选中项。
struct EditorUI::PanelContext {
    Renderer& renderer;
    Scene& scene;
    AssetManager& assets;
    const RenderedFrame& frame;
    const EditorPresentation& presentation;
    RenderFrameOptions& options;
    ModelImportAction& model;
    ProjectDocument& document;
    MaterialTextures& textures;
    const MaterialTextureAction& texture;
    EditorWindowControls* windowControls;
    ProjectInteraction* project;
    Workspace* workspace;

    void submit(ProjectActionKind kind, std::string value = {}) {
        if (project && !project->action) project->action = ProjectAction{kind, project->generation, std::move(value)};
    }
};

}
