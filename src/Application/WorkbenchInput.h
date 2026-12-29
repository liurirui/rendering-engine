#pragma once

#include "Workspace.h"

namespace realtimerenderingengine {

enum class TransformTool { Select, Translate, Rotate, Scale };
enum class WorkbenchKey { None, Escape, Maximize, Focus, Select, Translate, Rotate, Scale, Undo, Redo, DeleteObject };

// 平台事件合并后的单帧快照。指针与上一呈现的 visible 共用左上原点的逻辑窗口坐标。
struct WorkbenchInput {
    glm::vec2 pointer{};
    float wheel = 0.f;
    glm::vec3 flight{}; // 向右、世界向上、向前的按键意图。
    WorkbenchKey key = WorkbenchKey::None;
    bool focused = true;
    bool popup = false;
    bool text = false;
    bool panelActive = false;
    bool panelMouse = false;
    bool panelKeyboard = false;
    bool escapeOwned = false;
    bool ctrl = false;
    bool shift = false;
    bool alt = false;
    bool leftPressed = false;
    bool leftDown = false;
    bool rightDown = false;
};

struct WorkbenchActions {
    WorkbenchInput input;
    bool cancel = false;
    bool beginScene = false;
    bool allowLook = false;
    float cameraWheel = 0.f;
    bool temporalKeys = false;
    WorkbenchKey command = WorkbenchKey::None;
};

// 持续手势由真实持有者报告。路由只决定本帧能否开始、延续、结束，不复制相机或文档状态。
WorkbenchActions routeWorkbench(const WorkbenchInput& input, const PresentedViewport* previous,
    bool looking, bool dragging);

}
