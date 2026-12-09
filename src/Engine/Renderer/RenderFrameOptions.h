#pragma once

#include <Base/Constants.h>
#include <glm/vec4.hpp>

NAMESPACE_START

enum class PostProcessEffect {
    None,
    Bloom,
    RadialBlur,
    MotionBlur,
    Cartoon,
    Ripple
};

enum class DisplayAntiAliasing { None, FXAA };

struct DisplayOptions {
    bool enabled = false;
    float exposure = 1.35f;
    DisplayAntiAliasing antiAliasing = DisplayAntiAliasing::None;
};

struct RenderFrameOptions {
    glm::vec4 clearColor{0.0f, 0.0f, 0.0f, 1.0f};
    PostProcessEffect effect = PostProcessEffect::None;
    float time = 0.0f;
    bool debugLightMarkers = false;
    // Set for a camera cut or other discontinuity in the current view.
    bool resetMotionHistory = false;
    DisplayOptions display;
};

NAMESPACE_END
