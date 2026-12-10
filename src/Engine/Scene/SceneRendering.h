#pragma once

#include <Renderer/RenderFrameInput.h>

NAMESPACE_START
class Scene;

// Refresh world transforms and collect visible instances for synchronous submission.
// Matrices and bounds are copied. Assets and the light collection remain alive with the result.
RenderFrameInput extractRenderFrameInput(Scene& scene);

NAMESPACE_END
