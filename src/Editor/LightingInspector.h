#pragma once

#include <Application/ProjectLighting.h>

namespace realtimerenderingengine {
struct CameraView;
struct RenderFrameOptions;
struct RenderedFrame;

// 修改后的草稿由调用者交给文档。检查器不持有场景节点或渲染资源。
std::optional<LightingState> lightingMenu(const CameraView& view, float width);
bool lightingFields(LightingState& state, RenderFrameOptions& options, const RenderedFrame& frame);

}
