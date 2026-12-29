#pragma once

#include "ViewerSession.h"
#include <Application/ProjectInteraction.h>
#include <Engine/Renderer/Renderer.h>
#include <map>

namespace realtimerenderingengine {

struct ViewerProject {
    ViewerProject(RenderContext& context, const std::string& rootPath, ViewerSceneKind kind, ViewerLegacyScene legacy,
        const ViewerShadowOptions& shadow, const ViewerImportOptions& imports, bool restored);

    AssetManager assets;
    Renderer renderer;
    ViewerSession session;
};

// 只用于新建的风汐岛模板，另存项目由文档恢复实际保留的演员和机位。
void addIslandPerformers(ViewerProject& project);

struct ViewerProjectUpdate {
    bool closeWindow = false;
    // 转交旧项目，让宿主在设备安全边界排空上传和上一帧引用。
    std::unique_ptr<ViewerProject> previous;
};

// 首次启动沿用命令行设置。替换成功后传入尚未销毁的旧项目，重建新文档的效果初值。
void prepareViewerProjectFrame(ViewerSession& session, ViewerSceneKind launchKind, RenderFrameOptions& options,
    std::optional<unsigned> tick, const ViewerProject* replaced = nullptr);

class ViewerProjects {
public:
    ViewerProjects(RenderContext& context, std::string rootPath, ViewerLegacyScene legacy,
        const ViewerShadowOptions& shadow, ViewerSceneKind kind, const ViewerImportOptions& imports,
        const std::filesystem::path& projectPath);

    ViewerProject& current() { return *active_; }
    ProjectInteraction interaction();
    ViewerProjectUpdate apply(const ProjectAction& action);

private:
    std::unique_ptr<ViewerProject> create(ViewerSceneKind kind, ViewerLegacyScene legacy,
        const ViewerImportOptions& imports, bool restore);
    std::unique_ptr<ViewerProject> open(const std::filesystem::path& path);
    bool canSave() const;
    bool save(const std::filesystem::path& path);
    ViewerProjectUpdate leave(ProjectAction action);
    ViewerProjectUpdate confirmLeave();

    RenderContext& context_;
    std::string rootPath_;
    ViewerLegacyScene legacy_;
    ViewerShadowOptions shadow_;
    std::unique_ptr<ViewerProject> active_;
    std::filesystem::path path_;
    std::map<ViewerSceneKind, std::filesystem::path> savedPaths_;
    std::vector<ProjectSceneChoice> choices_;
    std::optional<ProjectAction> leaving_;
    bool chooseSavePath_ = false;
    std::string status_;
    std::string missingUri_, retryPath_;
};

}
