#include "ProjectEffects.h"
#include "ProjectLighting.h"
#include "ProjectText.h"
#include <Renderer/Volume/VolumeProfile.h>
#include <limits>
#include <sstream>
#include <tuple>

NAMESPACE_START

namespace {
using namespace project_text;
using Options = RenderFrameOptions;

// 效果控制和帧诊断混在同一个结构中，预览、历史、发布和切换项目共用这一份白名单。
template<class T>
auto fields(T& o) {
    auto& d = o.display;
    auto& f = o.froxelFog;
    auto& r = o.pixelRipple;
    auto& s = o.screenSpaceReflection;
    auto& dof = o.depthOfField;
    return std::tie(o.clearColor, o.sceneStyle, d.exposure, d.autoExposure, d.grade, d.lens, d.toneCurve, d.filmicWhitePoint, d.dither,
        dof.enabled, dof.focusMeters, dof.fNumber, dof.sensorHeightMm, dof.maxRadiusPixels,
        o.analyticFog, f.enabled, f.directionalLighting, f.localLighting, f.temporal,
        f.tileSize, f.depthSlices, f.budgetTileLimit, o.screenSpaceAo,
        s.enabled, s.maxDistance, s.thickness, s.roughnessLimit, o.effect, o.bloom,
        o.radialBlur, o.shutterBlur, r.enabled, r.centerUV, r.amplitudePx, r.wavelengthPx, r.speedPxPerSecond, r.radiusPx);
}

Options snapshot(const Options& options) {
    Options result;
    ProjectEffects::copySettings(result, options);
    return result;
}

// 场景基值复用 Volume 配置格式，首条记录只存参数，不能带有未应用的混合或空间信息。
auto metadata(const VolumeProfile& v) {
    return std::tie(v.name, v.enabled, v.priority, v.global, v.center, v.radius, v.falloff, v.weight,
        v.fog.mode, v.exposure.mode, v.tone.mode, v.grade.mode, v.depthOfField.mode, v.lens.mode);
}

void restoreBase(Options& o, const VolumeProfile& base) {
    check(metadata(base) == metadata(VolumeProfile{}));
    const auto& fog = base.fog.settings;
    o.analyticFog = fog.analytic;
    o.froxelFog.enabled = fog.froxel;
    o.froxelFog.directionalLighting = fog.directional;
    auto& local = o.froxelFog.localLighting;
    local.enabled = fog.localLighting;
    local.scatteringAlbedo = fog.localScatteringAlbedo;
    local.anisotropy = fog.localAnisotropy;
    o.display.exposure = base.exposure.settings.manual;
    o.display.autoExposure = base.exposure.settings.automatic;
    o.display.toneCurve = base.tone.settings.curve;
    o.display.filmicWhitePoint = base.tone.settings.filmicWhite;
    o.display.dither = base.tone.settings.dither;
    o.display.grade = base.grade.settings;
    o.depthOfField = base.depthOfField.settings;
    o.display.lens = base.lens.settings;
}

template<class T>
auto groups(T& o) {
    auto& f = o.froxelFog;
    auto& local = f.localLighting;
    auto& ao = o.screenSpaceAo;
    auto& s = o.screenSpaceReflection;
    auto& b = o.bloom;
    auto& radial = o.radialBlur;
    auto& filter = radial.pixelFilter;
    auto& r = o.pixelRipple;
    auto& shutter = o.shutterBlur;
    auto& style = o.sceneStyle;
    const auto group = [](std::string_view key, auto&... values) { return std::make_pair(key, std::tie(values...)); };
    return std::make_tuple(
        group("background", o.clearColor.r, o.clearColor.g, o.clearColor.b, o.clearColor.a),
        group("style", style.mode, style.strength, style.softness, style.shadowTint.r, style.shadowTint.g, style.shadowTint.b),
        group("grid", f.tileSize, f.depthSlices, f.budgetTileLimit, local.depthSamples,
            local.maxLightsPerVoxel, local.maxShadowedLightsPerVoxel, f.temporal.enabled, f.temporal.jitter, f.temporal.feedback),
        group("occlusion", ao.enabled, ao.radius, ao.strength, ao.algorithm),
        group("reflection", s.enabled, s.maxDistance, s.thickness, s.roughnessLimit),
        group("post", o.effect, b.enabled, b.intensity, b.source, b.highlights.threshold, b.highlights.knee),
        group("radial", radial.centerUV.x, radial.centerUV.y, radial.strength, filter.enabled, filter.innerRadiusPx,
            filter.outerRadiusPx, filter.maxLengthPx, filter.sourceWeight, filter.samples),
        group("ripple", r.enabled, r.centerUV.x, r.centerUV.y, r.amplitudePx, r.wavelengthPx, r.speedPxPerSecond, r.radiusPx),
        group("shutter", shutter.shutterSeconds, shutter.maxRadiusPx, shutter.samples));
}

// 同一份字段表用于读、写与变更检测。辅助参数保留命名分组，以便定位损坏的项目。
template<class T, class Visit>
void extraFields(T& options, bool withStyle, Visit visit) {
    const auto apply = [&](const auto& group) {
        if (!withStyle && group.first == "style") return;
        std::apply([&](auto&... values) { visit(group.first, values...); }, group.second);
    };
    std::apply([&](const auto&... entries) { (apply(entries), ...); }, groups(options));
}

template<class T>
auto encoded(T value) {
    if constexpr (std::is_same_v<T, std::optional<bool>>) return value ? int(*value) : -1;
    else if constexpr (std::is_enum_v<T>) return static_cast<int>(value);
    else return value;
}

template<class T>
void decode(std::istream& in, T& value) {
    if constexpr (std::is_same_v<T, std::optional<bool>>) {
        const auto raw = number<int>(in);
        check(raw >= -1 && raw <= 1);
        if (raw != -1) value = bool(raw);
    } else if constexpr (std::is_same_v<T, bool>) {
        const auto raw = number(in);
        check(raw <= 1);
        value = raw != 0;
    } else if constexpr (std::is_enum_v<T>) {
        value = static_cast<T>(number<int>(in));
    } else {
        value = number<T>(in);
        if constexpr (std::is_floating_point_v<T>) check(std::isfinite(value));
    }
}

bool valid(const Options& o) {
    const auto& style = o.sceneStyle;
    if (style.mode != SceneStyle::Material && style.mode != SceneStyle::Illustrated && style.mode != SceneStyle::Cel)
        return false;
    const auto unit = [](float v) { return v >= 0.f && v <= 1.f; };
    if (!unit(style.strength) || !unit(style.softness) || style.softness > .5f ||
        !unit(style.shadowTint.r) || !unit(style.shadowTint.g) || !unit(style.shadowTint.b)) return false;
    const auto& f = o.froxelFog;
    const auto samples = o.radialBlur.pixelFilter.samples;
    const auto ao = o.screenSpaceAo.algorithm;
    const auto source = o.bloom.source;
    return f.tileSize && f.depthSlices && f.localLighting.depthSamples >= 1 && f.localLighting.depthSamples <= 8 &&
        f.temporal.feedback >= 0 && f.temporal.feedback <= 1 &&
        (ao == ScreenSpaceAoAlgorithm::Ssao || ao == ScreenSpaceAoAlgorithm::Gtao) &&
        (source == BloomSource::EmissiveMask || source == BloomSource::SceneHighlights) &&
        o.effect >= PostProcessEffect::None && o.effect <= PostProcessEffect::ShutterBlur &&
        (samples == RadialSampleCount::Four || samples == RadialSampleCount::Ten || samples == RadialSampleCount::Sixteen) &&
        o.shutterBlur.samples >= 3 && o.shutterBlur.samples <= 33 && o.shutterBlur.samples % 2 == 1;
}

constexpr std::size_t maxVolumeBytes = 4 * 1024 * 1024;
void writeSettings(std::ostream& out, const Options& o, bool withStyle = true) {
    check(valid(o));
    out << std::setprecision(std::numeric_limits<float>::max_digits10);
    extraFields(o, withStyle, [&](std::string_view group, auto... values) {
        out << group;
        ((out << ' ' << encoded(values)), ...);
        out << '\n';
    });
    std::vector<VolumeProfile> profiles(1);
    captureVolumeProfile(profiles.front(), o);
    profiles.insert(profiles.end(), o.volumeProfiles.begin(), o.volumeProfiles.end());
    std::ostringstream buffer;
    check(writeVolumeProfiles(buffer, profiles));
    const auto text = buffer.str();
    check(text.size() <= maxVolumeBytes);
    out << "profiles " << text.size() << '\n' << text;
}

Options readSettings(std::istream& in, bool withStyle = true) {
    Options next;
    extraFields(next, withStyle, [&](std::string_view group, auto&... values) {
        expect(in, group);
        (decode(in, values), ...);
    });
    check(valid(next));
    expect(in, "profiles");
    const auto size = number(in);
    check(size && size <= maxVolumeBytes && in.get() == '\n');
    std::string data(size, '\0');
    check(bool(in.read(data.data(), size)));
    std::istringstream buffer(data);
    auto& profiles = next.volumeProfiles;
    check(readVolumeProfiles(buffer, profiles) && !profiles.empty());
    restoreBase(next, profiles.front());
    profiles.erase(profiles.begin());
    return next;
}

// 面板会逐帧提供草稿。只比较数值，不在静止帧格式化整个配置或比较结构体填充字节。
auto profileValues(const VolumeProfile& v) {
    const auto& f = v.fog.settings;
    const auto& a = f.analytic;
    const auto& d = f.directional;
    const auto& e = v.exposure.settings.automatic;
    const auto& t = v.tone.settings;
    const auto& g = v.grade.settings;
    const auto& b = v.depthOfField.settings;
    const auto& l = v.lens.settings;
    return std::tie(a.enabled, a.color, a.extinction, a.referenceHeight, a.heightFalloff, a.maxDistance,
        f.froxel, d.enabled, d.scatteringAlbedo, d.anisotropy, f.localLighting, f.localScatteringAlbedo, f.localAnisotropy,
        v.exposure.settings.manual, e.enabled, e.includedPercentiles, e.exposureEv, e.brightenSeconds, e.darkenSeconds,
        t.curve, t.filmicWhite, t.dither, g.enabled, g.whiteBalance, g.contrast, g.shadows, g.midtones, g.highlights,
        b.enabled, b.focusMeters, b.fNumber, b.sensorHeightMm, b.maxRadiusPixels,
        l.enabled, l.vignette, l.vignetteRadius, l.distortion, l.chromaticAberration, l.zoom, l.grain);
}

bool same(const Options& a, const Options& b) {
    if (groups(a) != groups(b) || a.volumeProfiles.size() != b.volumeProfiles.size()) return false;
    VolumeProfile first, second;
    captureVolumeProfile(first, a);
    captureVolumeProfile(second, b);
    if (profileValues(first) != profileValues(second)) return false;
    return std::equal(a.volumeProfiles.begin(), a.volumeProfiles.end(), b.volumeProfiles.begin(),
        [](const auto& x, const auto& y) { return metadata(x) == metadata(y) && profileValues(x) == profileValues(y); });
}
}

void ProjectEffects::copySettings(Options& target, const Options& source) {
    target.volumeProfiles = source.volumeProfiles;
    fields(target) = fields(source);
}

struct ProjectEffects::Command final : EditCommand {
    ProjectEffects& owner;
    Options alternate;
    Command(ProjectEffects& effects, const Options& next) : owner(effects), alternate(snapshot(next)) {}
    // 文档历史独占这些字段，交换前已经构造好完整候选，不在发布阶段分配区域列表。
    bool apply(Scene& scene) override {
        if (&owner.scene_ != &scene || !owner.options_) return false;
        auto current = fields(*owner.options_);
        auto next = fields(alternate);
        current.swap(next);
        owner.options_->volumeProfiles.swap(alternate.volumeProfiles);
        owner.options_->resetMotionHistory = true;
        return true;
    }
    bool revert(Scene& scene) override { return apply(scene); }
};

std::unique_ptr<EditCommand> ProjectEffects::enableFogCommand() {
    if (!options_) return {};
    auto next = snapshot(*options_);
    enableLocalFog(next);
    return same(next, *options_) ? nullptr : std::make_unique<Command>(*this, next);
}

bool ProjectEffects::edit(const Options& draft, bool preview) {
    if (!options_ || (history_.previewing() && !active())) return false;
    if (same(*options_, draft)) return true;
    // 非法输入不得进入历史。用与存档相同的边界检查，包含区域名称、枚举、有限值和列表大小。
    try {
        std::ostringstream out;
        writeSettings(out, draft);
        std::istringstream in(out.str());
        if (!same(readSettings(in), draft)) return false;
    } catch (const std::invalid_argument&) {
        return false;
    }
    if (!preview) return !active() && history_.execute(scene_, std::make_unique<Command>(*this, draft));
    if (!active()) {
        before_ = snapshot(*options_);
        if (!history_.beginPreview()) {
            before_.reset();
            return false;
        }
    }
    copySettings(*options_, draft);
    options_->resetMotionHistory = true;
    return true;
}

bool ProjectEffects::acceptPanel(const Options& before, bool preview, bool cancel) {
    if (!options_ || same(*options_, before)) return true;
    auto draft = snapshot(*options_);
    copySettings(*options_, before);
    return cancel || edit(draft, preview);
}

bool ProjectEffects::finish(bool commit) {
    if (!active()) return false;
    auto next = snapshot(*options_);
    publish(std::move(before_));
    before_.reset();
    history_.endPreview();
    return !commit || edit(next);
}

void ProjectEffects::bind(Options& options) {
    if (bound()) throw std::logic_error("Effects already bound");
    initial_ = snapshot(options);
    options_ = &options;
    publish(std::move(loaded_));
    loaded_.reset();
}

void ProjectEffects::publish(State next) {
    if (!options_) loaded_ = std::move(next);
    else if (next) {
        fields(*options_) = fields(*next);
        options_->volumeProfiles.swap(next->volumeProfiles);
        options_->resetMotionHistory = true;
    }
}

void ProjectEffects::write(std::ostream& out) const {
    const auto* source = options_ ? options_ : loaded_ ? &*loaded_ : nullptr;
    // 未使用风格参数的工程继续写旧格式。关闭风格后也保留用户调过的参数。
    const SceneStyleSettings defaults;
    const bool styled = source && (source->sceneStyle.mode != defaults.mode ||
        source->sceneStyle.strength != defaults.strength || source->sceneStyle.softness != defaults.softness ||
        source->sceneStyle.shadowTint != defaults.shadowTint);
    out << "effects " << (styled ? 2 : 1) << ' ' << int(source != nullptr) << '\n';
    if (source) writeSettings(out, *source, styled);
}

ProjectEffects::State ProjectEffects::read(std::istream& in, bool present) const {
    if (!present) return initial_;
    expect(in, "effects");
    const auto version = number(in);
    check(version == 1 || version == 2);
    const auto enabled = number(in);
    check(enabled <= 1);
    if (!enabled) return initial_;
    return readSettings(in, version == 2);
}

NAMESPACE_END
