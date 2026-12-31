#include "ViewerReplayDriver.h"
#include "ViewerWindowPresentation.h"
#include "ViewerProjectReplay.h"
#include "ViewerLightingReplay.h"
#include "ViewerClockSmoke.h"

namespace realtimerenderingengine {

std::unique_ptr<ViewerReplayDriver> createViewerReplay(GLFWwindow* window, const ViewerWindowReplay& replay,
    bool clock, const char* backend) {
    if (clock) return std::make_unique<ViewerClockSmoke>();
    if (!replay.lightingTrace.empty()) return std::make_unique<ViewerLightingReplay>(window, replay.lightingTrace);
    return std::make_unique<ViewerProjectReplay>(window, replay.projectTrace / backend, replay.dpiReplay);
}

}
