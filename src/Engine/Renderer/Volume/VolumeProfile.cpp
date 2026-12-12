#include "VolumeProfile.h"

#include <glm/common.hpp>
#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <istream>
#include <limits>
#include <locale>
#include <ostream>
#include <sstream>
#include <string_view>
#include <type_traits>

NAMESPACE_START
namespace {

float volumeWeight(const VolumeProfile& profile, const glm::vec3& position) {
    if (!profile.enabled || !std::isfinite(profile.weight) || profile.weight <= 0.f) return 0.f;
    const float strength = (std::min)(profile.weight, 1.f);
    if (profile.global) return strength;
    if (!(profile.radius > 0.f && std::isfinite(profile.radius) && std::isfinite(profile.falloff))) return 0.f;
    const float distance = glm::length(position - profile.center);
    if (!(distance < profile.radius)) return 0.f;
    const float thickness = std::clamp(profile.falloff, 0.f, profile.radius);
    return thickness > 0.f ? strength * glm::smoothstep(0.f, thickness, profile.radius - distance) : strength;
}

void applyProfile(RenderFrameOptions& options, const VolumeProfile& profile, float weight) {
    const auto blend = [weight](auto& target, const auto& incoming) {
        if constexpr (std::is_same_v<std::decay_t<decltype(target)>, bool> ||
            std::is_enum_v<std::decay_t<decltype(target)>>) {
            if (weight >= .5f) target = incoming;
        } else {
            target = glm::mix(target, incoming, weight);
        }
    };
    const auto apply = [&](const auto& setting, auto update, auto bypass) {
        if (setting.mode == VolumeOverride::Blend) update(setting.settings);
        if (setting.mode == VolumeOverride::Bypass && weight >= .5f) bypass();
    };
    auto& display = options.display;
    auto& fog = options.analyticFog;
    apply(profile.fog, [&](const VolumeFogSettings& value) {
        blend(fog.enabled, value.analytic.enabled);
        blend(fog.color, value.analytic.color);
        blend(fog.extinction, value.analytic.extinction);
        blend(fog.referenceHeight, value.analytic.referenceHeight);
        blend(fog.heightFalloff, value.analytic.heightFalloff);
        blend(fog.maxDistance, value.analytic.maxDistance);
        auto& froxel = options.froxelFog;
        blend(froxel.enabled, value.froxel);
        blend(froxel.directionalLighting.enabled, value.directional.enabled);
        blend(froxel.directionalLighting.scatteringAlbedo, value.directional.scatteringAlbedo);
        blend(froxel.directionalLighting.anisotropy, value.directional.anisotropy);
        blend(froxel.localLighting.enabled, value.localLighting);
        blend(froxel.localLighting.scatteringAlbedo, value.localScatteringAlbedo);
        blend(froxel.localLighting.anisotropy, value.localAnisotropy);
    }, [&] { fog.enabled = options.froxelFog.enabled = false; });
    apply(profile.exposure, [&](const VolumeExposureSettings& value) {
        blend(display.exposure, value.manual);
        auto& automatic = display.autoExposure;
        blend(automatic.enabled, value.automatic.enabled);
        blend(automatic.includedPercentiles, value.automatic.includedPercentiles);
        blend(automatic.exposureEv, value.automatic.exposureEv);
        blend(automatic.brightenSeconds, value.automatic.brightenSeconds);
        blend(automatic.darkenSeconds, value.automatic.darkenSeconds);
    }, [&] { display.autoExposure.enabled = false; });
    apply(profile.tone, [&](const VolumeToneSettings& value) {
        blend(display.toneCurve, value.curve);
        blend(display.filmicWhitePoint, value.filmicWhite);
        blend(display.dither, value.dither);
    }, [&] { display.toneCurve = ToneCurve::Exponential; display.dither = false; });
    apply(profile.grade, [&](const SceneGradeOptions& value) {
        auto& grade = display.grade;
        blend(grade.enabled, value.enabled);
        blend(grade.whiteBalance, value.whiteBalance);
        blend(grade.contrast, value.contrast);
        blend(grade.shadows, value.shadows);
        blend(grade.midtones, value.midtones);
        blend(grade.highlights, value.highlights);
    }, [&] { display.grade.enabled = false; });
    apply(profile.depthOfField, [&](const DepthOfFieldOptions& value) {
        auto& dof = options.depthOfField;
        blend(dof.enabled, value.enabled);
        blend(dof.focusMeters, value.focusMeters);
        blend(dof.fNumber, value.fNumber);
        blend(dof.sensorHeightMm, value.sensorHeightMm);
        blend(dof.maxRadiusPixels, value.maxRadiusPixels);
    }, [&] { options.depthOfField.enabled = false; });
    apply(profile.lens, [&](const DisplayLensOptions& value) {
        auto& lens = display.lens;
        blend(lens.enabled, value.enabled);
        blend(lens.vignette, value.vignette);
        blend(lens.vignetteRadius, value.vignetteRadius);
        blend(lens.distortion, value.distortion);
        blend(lens.chromaticAberration, value.chromaticAberration);
        blend(lens.zoom, value.zoom);
        blend(lens.grain, value.grain);
    }, [&] { display.lens.enabled = false; });
}

constexpr std::string_view format = "RenderEngineVolume";
constexpr int version = 1;

// 文件中每组参数单独一行。诊断导出、纹理预算和每视口历史保持运行态。
template<class Profile, class Visit>
bool visitVolumeFields(Profile& profile, Visit visit) {
    auto& fog = profile.fog.settings;
    auto& automatic = profile.exposure.settings.automatic;
    auto& tone = profile.tone.settings;
    auto& grade = profile.grade.settings;
    auto& dof = profile.depthOfField.settings;
    auto& lens = profile.lens.settings;
    return visit("volume", profile.enabled, profile.priority, profile.global, profile.center.x, profile.center.y,
        profile.center.z, profile.radius, profile.falloff, profile.weight)
        && visit("fog", profile.fog.mode, fog.analytic.enabled, fog.froxel, fog.analytic.color.r, fog.analytic.color.g,
            fog.analytic.color.b, fog.analytic.extinction, fog.analytic.referenceHeight, fog.analytic.heightFalloff,
            fog.analytic.maxDistance, fog.directional.enabled, fog.directional.scatteringAlbedo.r,
            fog.directional.scatteringAlbedo.g, fog.directional.scatteringAlbedo.b, fog.directional.anisotropy,
            fog.localLighting, fog.localScatteringAlbedo.r, fog.localScatteringAlbedo.g, fog.localScatteringAlbedo.b, fog.localAnisotropy)
        && visit("exposure", profile.exposure.mode, profile.exposure.settings.manual, automatic.enabled,
            automatic.includedPercentiles.x, automatic.includedPercentiles.y, automatic.exposureEv.x,
            automatic.exposureEv.y, automatic.brightenSeconds, automatic.darkenSeconds)
        && visit("tone", profile.tone.mode, tone.curve, tone.filmicWhite, tone.dither)
        && visit("grade", profile.grade.mode, grade.enabled, grade.whiteBalance.r, grade.whiteBalance.g, grade.whiteBalance.b,
            grade.contrast, grade.shadows.r, grade.shadows.g, grade.shadows.b,
            grade.midtones.r, grade.midtones.g, grade.midtones.b, grade.highlights.r, grade.highlights.g, grade.highlights.b)
        && visit("depthOfField", profile.depthOfField.mode, dof.enabled, dof.focusMeters, dof.fNumber, dof.sensorHeightMm,
            dof.maxRadiusPixels)
        && visit("lens", profile.lens.mode, lens.enabled, lens.vignette, lens.vignetteRadius, lens.distortion,
            lens.chromaticAberration, lens.zoom, lens.grain);
}

template<class T>
bool validField(T value) {
    if constexpr (std::is_floating_point_v<T>) return std::isfinite(value);
    else if constexpr (std::is_same_v<T, VolumeOverride>) return value >= VolumeOverride::Inherit && value <= VolumeOverride::Bypass;
    else if constexpr (std::is_same_v<T, ToneCurve>) return value == ToneCurve::Exponential || value == ToneCurve::Filmic;
    else return true;
}

bool validProfileName(std::string_view name) {
    if (name.empty() || name.size() > 128) return false;

    for (std::size_t cursor = 0; cursor < name.size();) {
        const auto first = static_cast<unsigned char>(name[cursor++]);
        if (first < 0x80) {
            if (first < 0x20 || first == 0x7f) return false;
            continue;
        }
        unsigned following = 0;
        std::uint32_t scalar = 0;
        std::uint32_t minimum = 0;
        if (first >= 0xc2 && first <= 0xdf) {
            following = 1;
            scalar = first & 0x1f;
            minimum = 0x80;
        } else if (first >= 0xe0 && first <= 0xef) {
            following = 2;
            scalar = first & 0x0f;
            minimum = 0x800;
        } else if (first >= 0xf0 && first <= 0xf4) {
            following = 3;
            scalar = first & 0x07;
            minimum = 0x10000;
        } else {
            return false;
        }
        if (following > name.size() - cursor) return false;
        for (unsigned offset = 0; offset < following; ++offset) {
            const auto next = static_cast<unsigned char>(name[cursor++]);
            if ((next & 0xc0u) != 0x80u) return false;
            scalar = (scalar << 6) | (next & 0x3fu);
        }
        // 排除过长编码、UTF-16 代理区和 Unicode 范围外的值。
        if (scalar < minimum || scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)) return false;
    }
    return true;
}

bool validProfile(const VolumeProfile& profile) {
    if (!validProfileName(profile.name) || profile.weight < 0.f || profile.weight > 1.f ||
        profile.radius <= 0.f || profile.falloff < 0.f) return false;
    return visitVolumeFields(profile, [](const char*, const auto&... values) { return (validField(values) && ...); });
}

template<class T>
auto storedValue(T value) {
    if constexpr (std::is_enum_v<T>) return static_cast<int>(value);
    else return value;
}

template<class T>
bool readField(std::istream& input, T& value) {
    if constexpr (std::is_enum_v<T>) {
        int raw = 0;
        if (!(input >> raw)) return false;
        value = static_cast<T>(raw);
    } else if (!(input >> value)) {
        return false;
    }
    return validField(value);
}

} // 匿名命名空间结束

void applyVolumeProfiles(RenderFrameOptions& options, const glm::vec3& viewPosition) {
    if (options.volumeProfiles.empty()) return;
    struct Influence {
        const VolumeProfile* profile;
        float weight;
    };
    std::vector<Influence> influences;
    for (const auto& profile : options.volumeProfiles) {
        const auto weight = volumeWeight(profile, viewPosition);
        if (weight > 0.f) influences.push_back({&profile, weight});
    }
    std::stable_sort(influences.begin(), influences.end(), [](const Influence& a, const Influence& b) {
        return a.profile->priority < b.profile->priority;
    });
    for (const auto& influence : influences) applyProfile(options, *influence.profile, influence.weight);
}

void captureVolumeProfile(VolumeProfile& volume, const RenderFrameOptions& options) {
    const auto& froxel = options.froxelFog;
    volume.fog.settings = {options.analyticFog, froxel.enabled, froxel.directionalLighting,
        froxel.localLighting.enabled, froxel.localLighting.scatteringAlbedo, froxel.localLighting.anisotropy};
    volume.exposure.settings = {options.display.exposure, options.display.autoExposure};
    volume.tone.settings = {options.display.toneCurve, options.display.filmicWhitePoint, options.display.dither};
    volume.grade.settings = options.display.grade;
    volume.depthOfField.settings = options.depthOfField;
    volume.depthOfField.settings.exportCircleOfConfusion = false;
    volume.lens.settings = options.display.lens;
}

bool writeVolumeProfiles(std::ostream& output, const std::vector<VolumeProfile>& profiles) {
    if (!std::all_of(profiles.begin(), profiles.end(), validProfile)) return false;
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text << std::setprecision(std::numeric_limits<float>::max_digits10);
    text << format << ' ' << version << ' ' << profiles.size() << '\n';
    for (const auto& profile : profiles) {
        text << "profile " << std::quoted(profile.name) << '\n';
        visitVolumeFields(profile, [&](const char* group, const auto&... values) {
            text << group;
            ((text << ' ' << storedValue(values)), ...);
            text << '\n';
            return static_cast<bool>(text);
        });
    }
    return text && static_cast<bool>(output << text.str());
}

bool readVolumeProfiles(std::istream& input, std::vector<VolumeProfile>& destination) {
    if (!input) return false;
    std::istream source(input.rdbuf());
    source.imbue(std::locale::classic());
    std::string magic;
    int parsedVersion = 0;
    std::int64_t count = 0;
    if (!(source >> magic >> parsedVersion >> count) || magic != format || parsedVersion != version || count < 0)
        return false;
    std::vector<VolumeProfile> profiles;
    for (std::int64_t index = 0; index < count; ++index) {
        VolumeProfile profile;
        std::string marker;
        if (!(source >> marker >> std::quoted(profile.name)) || marker != "profile") return false;
        const bool fieldsRead = visitVolumeFields(profile, [&](const char* group, auto&... values) {
            return static_cast<bool>(source >> marker) && marker == group && (readField(source, values) && ...);
        });
        if (!fieldsRead || !validProfile(profile)) return false;
        profiles.push_back(std::move(profile));
    }
    source >> std::ws;
    if (!source.eof() || source.bad()) return false;
    destination = std::move(profiles);
    return true;
}

NAMESPACE_END
