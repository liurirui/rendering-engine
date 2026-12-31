#include "ViewerReplayDriver.h"
#include "ViewerWindowPresentation.h"
#include "ViewerProjectReplay.h"
#include "ViewerLightingReplay.h"
#include "ViewerClockSmoke.h"
#include "ViewerWindowRecovery.h"
#include "ViewerModelReplay.h"

namespace realtimerenderingengine {

void configureReplayImports(const ViewerWindowReplay& replay, ViewerImportOptions& imports) {
    if (replay.clock) {
        imports.path = "tests/fixtures/two_joints_morph.gltf";
        imports.play = true;
    } else if (replay.hasModelReplay()) {
        // 允许首笔超预算，三个资源分别占一帧，确保首笔提交后可操作在途请求。
        imports.path = ViewerModelReplay::fixture;
        imports.budget = {1, 100.0};
    }
}

std::unique_ptr<ViewerReplayDriver> createViewerReplay(GLFWwindow* window, const ViewerWindowReplay& replay,
    RenderContext& context, const char* backend) {
    if (replay.recoverWindow())
        return std::make_unique<ViewerWindowRecovery>(window, replay.recoveryDirectory / backend, context);
    if (replay.hasModelReplay()) return std::make_unique<ViewerModelReplay>(replay.model);
    if (replay.clock) return std::make_unique<ViewerClockSmoke>();
    if (!replay.lightingTrace.empty()) return std::make_unique<ViewerLightingReplay>(window, replay.lightingTrace);
    if (replay.projectTrace.empty()) return nullptr;
    return std::make_unique<ViewerProjectReplay>(window, replay.projectTrace / backend, replay.dpiReplay);
}

}
