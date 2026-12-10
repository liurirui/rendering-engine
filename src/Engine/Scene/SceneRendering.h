#pragma once

#include <Renderer/RenderFrameInput.h>

NAMESPACE_START
class Scene;

// Refresh world transforms and collect visible instances for synchronous submission.
// Matrices and bounds are copied. Assets and the light collection remain alive with the result.
RenderFrameInput extractRenderFrameInput(Scene& scene);
// Match prior poses in the caller's previous simulation snapshot. Neither snapshot advances on submission.
RenderFrameInput extractRenderFrameInput(Scene& scene, const RenderFrameInput& previous);

NAMESPACE_END
