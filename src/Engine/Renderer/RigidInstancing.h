#pragma once

#include "RenderQueue.h"

NAMESPACE_START

class Frustum;
class RenderContext;

// 调用方已绑定首项的管线与参数。返回实际消耗的连续项数，至少为一。
// previousClipFromWorld 仅在速度阶段传入；光源视锥只用于逐项检查阴影投射体。
// 只有已核验且关闭遮罩采样的标准速度变体允许相邻项跨材质合批。
std::size_t drawRenderRun(RenderContext& context, const Shader& shader, const std::vector<RenderItem>& items,
    std::size_t first, bool enabled, InstancingStats* stats, const glm::mat4* previousClipFromWorld = nullptr,
    const Frustum* lightFrustum = nullptr, bool opaqueVelocity = false);

NAMESPACE_END
