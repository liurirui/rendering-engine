#pragma once

#include <Base/Constants.h>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>
#include <algorithm>
#include <cmath>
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

enum class BloomSource { EmissiveMask, SceneHighlights };

struct BloomHighlights {
    // Exposure-independent linear Rec.709 luminance. Knee is a half-width in the same units.
    float threshold = 1.0f;
    float knee = 0.5f;
    bool operator==(const BloomHighlights& other) const { return threshold == other.threshold && knee == other.knee; }
};

struct BloomOptions {
    // An unspecified value preserves the legacy effect presets.
    std::optional<bool> enabled;
    float intensity = 1.0f;
    BloomSource source = BloomSource::EmissiveMask;
    BloomHighlights highlights;
};

enum class RadialSampleCount { Four = 4, Ten = 10, Sixteen = 16 };

struct RadialPixelFilter {
    bool enabled = false;
    float innerRadiusPx = 0.0f;
    float outerRadiusPx = 0.0f; // Equal radii select a hard boundary.
    float maxLengthPx = 48.0f;
    float sourceWeight = 0.5f;
    RadialSampleCount samples = RadialSampleCount::Ten;
};

struct RadialBlurOptions {
    // Normalized viewport coordinates, with (0, 0) at the lower left.
    glm::vec2 centerUV{0.5f, 0.5f};
    // Fraction of the distance from each pixel to the center sampled by the furthest tap.
    float strength = 0.3f;
    RadialPixelFilter pixelFilter;
};

struct PixelRippleOptions {
    bool enabled = false;
    glm::vec2 centerUV{0.5f, 0.5f}; // Lower-left viewport origin.
    float amplitudePx = 4.0f;
    float wavelengthPx = 32.0f;
    float speedPxPerSecond = 64.0f;
    float radiusPx = 96.0f; // Displacement fades to zero here.
    float startTimeSeconds = 0.0f; // Same clock as RenderFrameOptions::time.
};

// The host chooses the viewport slot and advances its generation when reusing the slot.
struct RenderViewId {
    std::uint64_t slot = 0;
    std::uint64_t generation = 0;

    bool operator==(const RenderViewId& other) const {
        return slot == other.slot && generation == other.generation;
    }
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
    PixelRippleOptions pixelRipple;
    RenderViewId viewId; // The default pair preserves single-view callers.
    // Subpixel displacement of rasterized features, in render-target pixels (+right, +up).
    glm::vec2 jitterPixels{0.f};
};

struct ResolvedPostProcess {
    bool bloomEnabled;    // The resolved switch stays editable even at zero intensity.
    float bloomIntensity; // Positive only when the Bloom stage should be scheduled.
    PostProcessEffect lensEffect;
    RadialBlurOptions radialBlur;
    float time;
    std::optional<BloomHighlights> sceneHighlights;
    PixelRippleOptions pixelRipple;
};

inline ResolvedPostProcess resolvePostProcess(const RenderFrameOptions& options) {
    const bool enabled = options.bloom.enabled.value_or(options.effect != PostProcessEffect::None);
    const float intensity = options.bloom.intensity;
    std::optional<BloomHighlights> highlights;
    if (options.bloom.source == BloomSource::SceneHighlights) {
        highlights = options.bloom.highlights;
        const BloomHighlights defaults;
        highlights->threshold = std::isfinite(highlights->threshold) ? (std::max)(0.0f, highlights->threshold) : defaults.threshold;
        const float knee = std::isfinite(highlights->knee) ? highlights->knee : defaults.knee;
        highlights->knee = std::clamp(knee, 0.0f, highlights->threshold);
    }
    return {enabled, enabled && std::isfinite(intensity) && intensity > 0.0f ? intensity : 0.0f,
        options.effect == PostProcessEffect::Bloom ? PostProcessEffect::None : options.effect,
        options.radialBlur, options.time, highlights, options.pixelRipple};
}

NAMESPACE_END
