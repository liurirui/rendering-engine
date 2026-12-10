#pragma once

#include <Renderer/RenderFrameInput.h>

NAMESPACE_START
class Scene;

// Refresh world transforms and collect visible instances for synchronous submission.
// Matrices and bounds are copied, assets are shared, and lights are borrowed from scene.
RenderFrameInput extractRenderFrameInput(Scene& scene);

NAMESPACE_END
