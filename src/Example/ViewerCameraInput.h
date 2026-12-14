#pragma once

#include "FlyCameraController.h"
#include <Editor/WorkbenchInput.h>

namespace realtimerenderingengine {

inline glm::vec3 applyCameraInput(FlyCameraController& camera, const WorkbenchActions& actions, glm::vec3 motion) {
    // 即使被拒绝也记录右键电平，避免移回视口或关闭弹窗时把长按当成新手势。
    const bool looking = camera.updateLookCapture(actions.input.rightDown, actions.allowLook, false);
    if (actions.cameraWheel != 0.f) camera.scroll(actions.cameraWheel);
    return looking ? motion : glm::vec3(0.f);
}

// 兼容单独驱动相机和无界面的宿主。普通工作台共用同一次路由结果。
inline glm::vec3 routeCameraInput(FlyCameraController& camera, const PresentedViewport* previous,
    bool focused, bool rightDown, glm::vec3 motion) {
    if (!ImGui::GetCurrentContext()) {
        return camera.updateLookCapture(rightDown, focused, false) ? motion : glm::vec3(0.f);
    }
    auto input = readWorkbenchInput();
    input.focused &= focused;
    input.rightDown = rightDown;
    return applyCameraInput(camera, routeWorkbench(input, previous, camera.isLooking(), false), motion);
}

}
