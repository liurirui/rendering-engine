#pragma once

#include <Renderer/RenderFrameInput.h>

NAMESPACE_START
class Scene;

struct SceneMotion {
    float seconds = 0.f;
    glm::vec2 wind{.8f, .6f}; // 世界 XZ 平面的相对风力，零向量表示静止。
};

// 更新世界变换，并收集可见实例供同步提交。
// 矩阵和包围体按值复制，提取结果持有资产与光源集合以保证其存活。
RenderFrameInput extractRenderFrameInput(Scene& scene, SceneMotion motion = {});
// 从调用方的上一份模拟快照中匹配先前姿态。提交操作保留两份快照各自的时刻。
RenderFrameInput extractRenderFrameInput(Scene& scene, const RenderFrameInput& previous, SceneMotion motion = {});

NAMESPACE_END
