#pragma once

#include "FlyCameraController.h"
#include <Application/WorkbenchInput.h>

namespace realtimerenderingengine {

inline glm::vec3 applyCameraInput(FlyCameraController& camera, const WorkbenchActions& actions) {
    // 即使被拒绝也记录右键电平，避免移回视口或关闭弹窗时把长按当成新手势。
    const bool looking = camera.updateLookCapture(actions.input.rightDown, actions.allowLook, false);
    if (actions.cameraWheel != 0.f) camera.scroll(actions.cameraWheel);
    return looking ? actions.input.flight : glm::vec3(0.f);
}

}
