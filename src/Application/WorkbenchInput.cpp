#include "WorkbenchInput.h"

namespace realtimerenderingengine {

WorkbenchActions routeWorkbench(const WorkbenchInput& input, const PresentedViewport* previous,
    bool looking, bool dragging) {
    WorkbenchActions result{input};
    const bool escape = input.key == WorkbenchKey::Escape;
    const bool scene = previous && !previous->remapped && previous->content == EditorDisplayContent::Scene;
    const bool editable = scene && !previous->layout.presentation;
    const bool overView = scene && !input.panelMouse && previous->layout.visible.contains(input.pointer);
    if (!input.focused || input.popup || (escape && input.escapeOwned)) {
        result.cancel = true;
        return result;
    }
    // 捕获优先于悬停位置。释放帧仍属于原手势，不能穿透到下方窗口。
    if (dragging) {
        result.cancel = !editable || escape;
        return result;
    }
    if (looking) {
        result.allowLook = scene && !escape;
        result.cancel = !result.allowLook;
        if (result.allowLook && overView) result.cameraWheel = input.wheel;
        return result;
    }
    if (input.text || input.panelActive) return result;
    if (escape) {
        result.cancel = true;
        if (!input.leftDown && !input.rightDown) result.command = WorkbenchKey::Escape;
        return result;
    }
    if (input.leftPressed || input.leftDown) {
        result.beginScene = editable && overView && input.leftPressed;
        return result;
    }
    result.allowLook = overView;
    if (overView) result.cameraWheel = input.wheel;
    if (input.rightDown) return result;
    // 仅有面板的导航焦点时仍可开始右键观察，也允许显式工作台命令。
    result.temporalKeys = !input.panelKeyboard;
    if (editable || input.key == WorkbenchKey::Maximize) result.command = input.key;
    return result;
}

}
