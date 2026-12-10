#pragma once

#include <Base/Constants.h>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>
#include <cstdint>
#include <optional>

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

enum class SceneSampleFallback { None, InvalidRequest, UnsupportedAttachments, TargetCreationFailed, PreviousResolveFailed };

inline const char* sceneSampleFallbackText(SceneSampleFallback reason) {
    switch (reason) {
    case SceneSampleFallback::None: return "none";
    case SceneSampleFallback::InvalidRequest: return "invalid sample request";
    case SceneSampleFallback::UnsupportedAttachments: return "unsupported attachment samples";
    case SceneSampleFallback::TargetCreationFailed: return "target creation failed";
    case SceneSampleFallback::PreviousResolveFailed: return "previous resolve failed";
    }
    return "unknown";
}

struct DisplayOptions {
    bool enabled = false;
    float exposure = 1.35f;
    DisplayAntiAliasing antiAliasing = DisplayAntiAliasing::None;
};

struct BloomOptions {
    // An unspecified value preserves the legacy effect presets.
    std::optional<bool> enabled;
    float intensity = 1.0f;
};

struct RadialBlurOptions {
    // Normalized viewport coordinates, with (0, 0) at the lower left.
    glm::vec2 centerUV{0.5f, 0.5f};
    // Fraction of the distance from each pixel to the center sampled by the furthest tap.
    float strength = 0.3f;
};

struct RenderFrameOptions {
    glm::vec4 clearColor{0.0f, 0.0f, 0.0f, 1.0f};
    PostProcessEffect effect = PostProcessEffect::None;
    float time = 0.0f;
    bool debugLightMarkers = false;
    // Set for a camera cut or other discontinuity in the current view.
    bool resetMotionHistory = false;
    DisplayOptions display;
    // Maximum scene sample count. One of 1, 2 or 4.
    std::uint32_t sceneSamples = 1;
    BloomOptions bloom;
    RadialBlurOptions radialBlur;
};

NAMESPACE_END
