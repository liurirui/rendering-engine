#pragma once

#include "ViewerWindowPresentation.h"
#include <Application/ProjectInteraction.h>
#include <algorithm>
#include <Application/WorkbenchInput.h>

namespace realtimerenderingengine {

class ViewerSession;
class WorkbenchSelection;
struct RenderedFrame;
struct FroxelFogOptions;

// 使用默认工作区发出真实输入，对照图冻结场景时间，流动序列按 60 Hz 取样。
class ViewerLightingReplay {
public:
    ViewerLightingReplay(GLFWwindow* window, const std::filesystem::path& output, const std::filesystem::path& root);
    double frameTime() const { return frame_ > 120 ? double((std::min)(frame_, 180u) - 120) / 60. : 0.; }
    bool wantsPixels() const { return !capture_.empty(); }
    bool complete() const { return complete_; }
    void afterEditorDraw(ViewerSession& session, const RenderedFrame& frame, const WorkbenchSelection& selection,
        std::optional<ProjectAction>& action, FroxelFogOptions& options, const WorkbenchActions& actions);
    bool afterPresent(const ViewerWindowStatus& status, const std::vector<std::uint8_t>& rgb, double seconds);

private:
    void replayAssets(ViewerSession& session, const WorkbenchSelection& selection,
        std::optional<ProjectAction>& action, unsigned step);
    void replayDocument(ViewerSession& session, std::optional<ProjectAction>& action, unsigned step);
    void replayRecovery(ViewerSession& session, const WorkbenchSelection& selection,
        std::optional<ProjectAction>& action, unsigned step);
    std::uint64_t recoverySelection_ = 0;
    std::string originalProject_;
    std::uint64_t droppedRoot_ = 0;
    void replayColors(ViewerSession& session, const WorkbenchSelection& selection, unsigned step);
    void replayTransforms(ViewerSession& session, const WorkbenchSelection& selection, unsigned step);
    void replaySelection(ViewerSession& session, const WorkbenchSelection& selection, unsigned step);
    void replayLookRelease(ViewerSession& session, const WorkbenchActions& actions, unsigned step);
    void replayCapture(ViewerSession& session, unsigned step);
    GLFWwindow* window_;
    std::filesystem::path output_, legacyProject_;
    std::string capture_;
    unsigned frame_ = 0;
    bool complete_ = false;
    std::uint64_t generation_ = 0;
    float savedIntensity_ = 0.f, savedExtinction_ = 0.f;
    double frameSeconds_ = 0.;
    unsigned timedFrames_ = 0;
};

}
