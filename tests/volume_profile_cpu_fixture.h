#pragma once

#include <Engine/Renderer/Volume/VolumeProfile.h>
#include <sstream>
#include <stdexcept>

namespace volume_test {

inline void verifyProfiles() {
    using namespace realtimerenderingengine;
    const auto check = [](bool condition, const char* problem) { if (!condition) throw std::runtime_error(problem); };
    RenderFrameOptions input;
    input.display.exposure = 2.f;
    input.display.autoExposure.enabled = true;
    input.display.toneCurve = ToneCurve::Filmic;
    input.display.dither = true;
    input.display.grade.enabled = true;
    input.display.lens.enabled = true;
    input.analyticFog.enabled = true;
    input.froxelFog.enabled = true;
    input.depthOfField.enabled = true;
    VolumeProfile base;
    base.name = "全局默认 🌫";
    base.priority = -2;
    captureVolumeProfile(base, input);
    base.exposure.mode = VolumeOverride::Blend;
    base.exposure.settings.manual = .4f;

    VolumeProfile local;
    local.name = "出口 \"室外\"";
    local.global = false;
    local.center = {1.f, 0.f, 0.f};
    local.radius = 4.f;
    local.falloff = 2.f;
    local.priority = 8;
    captureVolumeProfile(local, input);
    local.exposure.mode = VolumeOverride::Blend;
    local.exposure.settings.manual = 1.2f;
    local.fog.mode = local.grade.mode = local.tone.mode = local.depthOfField.mode = local.lens.mode = VolumeOverride::Bypass;
    input.volumeProfiles = {local, base};
    std::ostringstream file;
    check(writeVolumeProfiles(file, input.volumeProfiles), "Volume profile did not serialize");
    std::istringstream reopened(file.str());
    std::vector<VolumeProfile> loaded;
    check(readVolumeProfiles(reopened, loaded) && loaded.size() == 2 && loaded.front().name == local.name &&
        loaded.back().name == base.name, "Volume profile file did not reopen");
    std::ostringstream writtenAgain;
    check(writeVolumeProfiles(writtenAgain, loaded) && writtenAgain.str() == file.str(), "saved profile values changed on round trip");
    const auto checkMix = [&](float x, float expectedExposure, bool bypass) {
        RenderFrameOptions result = input;
        result.volumeProfiles = loaded;
        applyVolumeProfiles(result, {x, 0.f, 0.f});
        check(std::abs(result.display.exposure - expectedExposure) < .0001f, "profile order or spherical blend altered exposure");
        check(result.analyticFog.enabled == !bypass && result.froxelFog.enabled == !bypass &&
            result.display.grade.enabled == !bypass && result.display.lens.enabled == !bypass &&
            result.display.dither == !bypass && result.depthOfField.enabled == !bypass &&
            result.display.toneCurve == (bypass ? ToneCurve::Exponential : ToneCurve::Filmic),
            "per-effect Volume bypass did not apply at the blend threshold");
    };
    checkMix(6.f, .4f, false);
    checkMix(4.5f, .525f, false);
    checkMix(4.f, .8f, true);
    checkMix(1.f, 1.2f, true);
    check(input.display.exposure == 2.f && input.analyticFog.enabled && input.display.grade.enabled,
        "profile mixing modified the host's original controls");
    auto ordered = input;
    ordered.volumeProfiles[1].priority = ordered.volumeProfiles[0].priority;
    applyVolumeProfiles(ordered, local.center);
    check(std::abs(ordered.display.exposure - .4f) < .0001f, "same-priority Volume did not follow list order");

    std::istringstream wrongVersion("RenderEngineVolume 2 0");
    std::istringstream extra(file.str() + "junk");
    std::istringstream truncated(file.str().substr(0, file.str().size() / 2));
    check(!readVolumeProfiles(wrongVersion, loaded) && !readVolumeProfiles(extra, loaded) && !readVolumeProfiles(truncated, loaded),
        "malformed Volume file was accepted");
    const std::array invalidNames{std::string("\xff"), std::string("\xc0\xaf"), std::string("\xe2\x28\xa1"),
        std::string("\xed\xa0\x80"), std::string("\xf4\x90\x80\x80"), std::string("\xe2\x82")};
    for (const auto& invalidName : invalidNames) {
        auto invalidFile = file.str();
        const auto location = invalidFile.find(base.name);
        check(location != std::string::npos, "the UTF-8 input fixture could not find the second name");
        invalidFile.replace(location, base.name.size(), invalidName);
        std::istringstream malformedName(invalidFile);
        check(!readVolumeProfiles(malformedName, loaded), "invalid UTF-8 was accepted during profile loading");
        std::ostringstream retained;
        check(writeVolumeProfiles(retained, loaded) && retained.str() == file.str(),
            "a failed read modified previously loaded Volume profiles");
        auto malformed = loaded;
        malformed.front().name = invalidName;
        std::ostringstream rejected;
        check(!writeVolumeProfiles(rejected, malformed) && rejected.str().empty(), "invalid UTF-8 was written to a profile");
    }
    auto malformed = loaded;
    malformed.front().weight = -1.f;
    std::ostringstream output;
    check(!writeVolumeProfiles(output, malformed) && output.str().empty(), "invalid Volume settings were written");
}

} // 命名空间 volume_test 结束
