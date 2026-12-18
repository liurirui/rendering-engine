#include "ViewerProjects.h"

#include <Engine/Base/Logger.h>
#include <algorithm>
#include <stdexcept>

namespace realtimerenderingengine {
namespace {
namespace fs = std::filesystem;

const char* sceneHint(ViewerSceneKind kind) {
    switch (kind) {
    case ViewerSceneKind::Orrery: return "查看星核材质、室内微尘与斜窗暖光，切换主机位和近景";
    case ViewerSceneKind::Windtide: return "查看外部 glTF 城区的三级高差、湖港与材质，切到街景沿主路上山";
    case ViewerSceneKind::Showroom: return "切换机位观察车漆、灯组和轮毂，选中车身调整清漆强度和粗糙度";
    case ViewerSceneKind::PbrGrid: return "比较两排材质球的金属度与粗糙度";
    case ViewerSceneKind::Temporal: return "在渲染页切换时域视图，观察移动遮挡与细线";
    case ViewerSceneKind::LocalFog: return "选择盒雾或球雾，调节消光系数";
    case ViewerSceneKind::LightShaft: return "移动球体，观察聚光束中被遮挡的部分";
    case ViewerSceneKind::Character: return "在检查器中查看角色骨骼与动画播放";
    case ViewerSceneKind::Shadow: return "观察方向光阴影和接触边缘";
    case ViewerSceneKind::SpotShadow: return "改变聚光灯锥角，观察局部阴影";
    case ViewerSceneKind::PointShadow: return "从不同角度查看点光阴影";
    case ViewerSceneKind::Glass: return "对照条纹观察玻璃折射和吸收";
    case ViewerSceneKind::WeightedTransparency: return "查看相交半透明表面";
    case ViewerSceneKind::Default: return "原始场景与模型导入";
    }
    return "";
}
}

ViewerProject::ViewerProject(RenderContext& context, const std::string& rootPath, ViewerSceneKind kind,
    ViewerLegacyScene legacy, const ViewerShadowOptions& shadow, const ViewerImportOptions& imports, bool restored)
    : assets(context, rootPath), renderer(context, assets), session(assets, kind, legacy, shadow, imports, restored) {}

void prepareViewerProjectFrame(ViewerSession& session, ViewerSceneKind launchKind, RenderFrameOptions& options,
    std::optional<unsigned> tick, const ViewerProject* replaced) {
    const auto next = session.sceneEntry().kind;
    const auto previous = replaced ? replaced->session.sceneEntry().kind : launchKind;
    if (replaced) {
        // 即使打开相同预设，旧项目的后处理和局部区域也不能成为新文档的默认值。
        RenderFrameOptions defaults;
        defaults.bloom.enabled = false;
        ProjectEffects::copySettings(options, defaults);
    }
    options.sceneStyle = {};
    if (previous != next) {
        if (previous == ViewerSceneKind::Windtide) {
            options.analyticFog = {};
            options.nativeTaa = false;
            options.localLighting.mode = LocalLightingOptions{}.mode;
        }
        if (previous == ViewerSceneKind::Windtide || previous == ViewerSceneKind::Showroom) {
            options.screenSpaceAo = {};
            options.display.grade = {};
            options.display.exposure = DisplayOptions{}.exposure;
        }
        if (previous == ViewerSceneKind::Showroom) options.screenSpaceReflection.enabled = false;
        if (previous == ViewerSceneKind::LightShaft || previous == ViewerSceneKind::Orrery) {
            options.froxelFog.localLighting.depthSamples = FroxelLocalLightingOptions{}.depthSamples;
            if (options.froxelFog.budgetTileLimit) {
                options.froxelFog.tileSize = FroxelFogOptions{}.tileSize;
                options.froxelFog.budgetTileLimit = 0;
            }
        }
        if (previous == ViewerSceneKind::Temporal) options.nativeTaa = false;
        if (previous == ViewerSceneKind::LocalFog || previous == ViewerSceneKind::LightShaft || previous == ViewerSceneKind::Orrery) {
            options.froxelFog.enabled = false;
            options.analyticFog.extinction = RenderFrameOptions{}.analyticFog.extinction;
        }
    }
    if (replaced || previous != next) applyViewerSceneOptions(next, options);
    const auto& roots = session.scene().getRootChildren();
    if (std::any_of(roots.begin(), roots.end(), [](const auto& node) { return node->getFogMedium().has_value(); }))
        enableLocalFog(options);
    options.clearColor = session.clearColor();
    options.resetMotionHistory = true;
    if (tick) session.sampleTick(*tick, options);
}

ViewerProjects::ViewerProjects(RenderContext& context, std::string rootPath, ViewerLegacyScene legacy,
    const ViewerShadowOptions& shadow, ViewerSceneKind kind, const ViewerImportOptions& imports, const fs::path& projectPath)
    : context_(context), rootPath_(std::move(rootPath)), legacy_(legacy), shadow_(shadow) {
    for (const auto& scene : viewerScenes())
        choices_.push_back({scene.id, scene.label, sceneHint(scene.kind)});
    if (projectPath.empty()) active_ = create(kind, legacy_, imports, false);
    else {
        active_ = open(projectPath);
        if (!active_) throw std::runtime_error(status_);
        path_ = projectPath;
        status_ = active_->session.document().status();
        savedPaths_[active_->session.sceneEntry().kind] = path_;
    }
}

std::unique_ptr<ViewerProject> ViewerProjects::create(ViewerSceneKind kind, ViewerLegacyScene legacy,
    const ViewerImportOptions& imports, bool restore) {
    const auto* source = restore ? nullptr : viewerScene(kind).projectTemplate;
    auto project = std::make_unique<ViewerProject>(context_, rootPath_, kind, legacy, shadow_, imports,
        restore || source != nullptr);
    // 通过正常的项目加载器建立实例与编辑状态，模板路径不作为用户的保存目标。
    if (source && !project->session.loadProject(fs::u8path(project->assets.resolvePath(source)))) {
        throw std::runtime_error(std::string("Cannot open scene template ") + source + ". " +
            project->session.document().status());
    }
    return project;
}

std::unique_ptr<ViewerProject> ViewerProjects::open(const fs::path& path) {
    const auto preset = ProjectDocument::filePreset(path);
    const auto& scenes = viewerScenes();
    const auto found = std::find_if(scenes.begin(), scenes.end(), [&](const auto& scene) {
        return preset && *preset == scene.projectPreset;
    });
    if (found == scenes.end()) {
        status_ = "Open failed. Unrecognized or missing Viewer project.";
        return {};
    }

    std::string missingStatus;
    const auto onPreset = [&](ViewerLegacyScene legacy) -> std::unique_ptr<ViewerProject> {
        auto candidate = create(found->kind, legacy, {}, true);
        if (candidate->session.loadProject(path)) return candidate;
        const auto& document = candidate->session.document();
        status_ = document.status();
        if (document.missingAsset()) {
            missingStatus = status_;
            missingUri_ = document.missingAsset()->uri;
            retryPath_ = path.u8string();
        }
        return {};
    };
    if (auto candidate = onPreset(legacy_)) return candidate;
    // 两个旧宿主写过相同预设键。只有项目槽验证能区分其场景内容。
    if (found->kind == ViewerSceneKind::Default) {
        const auto alternate = legacy_ == ViewerLegacyScene::OpenGL ? ViewerLegacyScene::Vulkan : ViewerLegacyScene::OpenGL;
        if (auto candidate = onPreset(alternate)) {
            retryPath_.clear();
            missingUri_.clear();
            return candidate;
        }
        // 第二个候选可能只是不匹配预设，保留第一个候选已经确认缺失的来源。
        if (!missingStatus.empty()) status_ = missingStatus;
    }
    return {};
}

bool ViewerProjects::canSave() const {
    return !active_->session.hasPendingProjectWork() && !active_->session.document().previewing();
}

ProjectInteraction ViewerProjects::interaction() {
    auto& session = active_->session;
    return {session.scene().getInstanceId(), choices_, session.sceneEntry().id,
        path_.empty() ? session.sceneEntry().label : path_.filename().u8string(),
        status_, leaving_.has_value() && !chooseSavePath_, chooseSavePath_, canSave(), {}, missingUri_, retryPath_, session.showcaseSubject()};
}

bool ViewerProjects::save(const fs::path& path) {
    missingUri_.clear();
    retryPath_.clear();
    auto& session = active_->session;
    if (!canSave()) {
        status_ = "Save blocked. Finish pending uploads and edits.";
        return false;
    }
    if (!session.document().save(path)) {
        status_ = session.document().status();
        if (session.document().missingAsset()) missingUri_ = session.document().missingAsset()->uri;
        return false;
    }
    path_ = path;
    savedPaths_[session.sceneEntry().kind] = path;
    status_ = session.document().status();
    return true;
}

ViewerProjectUpdate ViewerProjects::leave(ProjectAction action) {
    leaving_ = std::move(action);
    if (active_->session.document().hasUnsavedChanges()) return {};
    return confirmLeave();
}

ViewerProjectUpdate ViewerProjects::confirmLeave() {
    const auto action = std::move(*leaving_);
    leaving_.reset();
    chooseSavePath_ = false;
    if (action.kind == ProjectActionKind::Close) return {true, {}};

    missingUri_.clear();
    retryPath_.clear();
    fs::path nextPath;
    std::unique_ptr<ViewerProject> candidate;
    try {
        if (action.kind == ProjectActionKind::Open) {
            nextPath = fs::u8path(action.value);
            candidate = open(nextPath);
        } else if (const auto* choice = findViewerScene(action.value)) {
            const auto remembered = savedPaths_.find(choice->kind);
            if (remembered == savedPaths_.end()) candidate = create(choice->kind, legacy_, {}, false);
            else {
                nextPath = remembered->second;
                candidate = open(nextPath);
                if (candidate && candidate->session.sceneEntry().kind != choice->kind) {
                    status_ = "Open failed. The remembered project now uses another scene preset.";
                    return {};
                }
            }
        }
    } catch (const std::exception& error) {
        status_ = std::string("Could not switch Viewer project. ") + error.what();
    }
    if (!candidate) return {};
    path_ = std::move(nextPath);
    if (!path_.empty()) savedPaths_[candidate->session.sceneEntry().kind] = path_;
    status_ = path_.empty() ? "Scene opened" : candidate->session.document().status();
    Logger::Info(std::string("Viewer project published. scene=") + candidate->session.sceneEntry().id +
        ", generation=" + std::to_string(candidate->session.scene().getInstanceId()));
    active_.swap(candidate);
    return {false, std::move(candidate)};
}

ViewerProjectUpdate ViewerProjects::apply(const ProjectAction& action) {
    if (action.generation != active_->session.scene().getInstanceId()) return {};
    switch (action.kind) {
    case ProjectActionKind::Save: {
        const bool saveAndLeave = chooseSavePath_;
        chooseSavePath_ = false;
        if (save(fs::u8path(action.value)) && saveAndLeave) return confirmLeave();
        return {};
    }
    case ProjectActionKind::Open:
    case ProjectActionKind::Close:
        if (!leaving_) return leave(action);
        return {};
    case ProjectActionKind::SelectScene:
        if (!leaving_ && action.value != active_->session.sceneEntry().id && findViewerScene(action.value)) return leave(action);
        return {};
    case ProjectActionKind::SaveBeforeLeaving:
        if (leaving_ && canSave()) {
            if (path_.empty()) chooseSavePath_ = true;
            else if (save(path_)) return confirmLeave();
        }
        return {};
    case ProjectActionKind::Discard:
        return leaving_ ? confirmLeave() : ViewerProjectUpdate{};
    case ProjectActionKind::Cancel:
        leaving_.reset();
        chooseSavePath_ = false;
        return {};
    }
    return {};
}

}
