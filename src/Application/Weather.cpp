#include "Weather.h"
#include "ParticleRandom.h"
#include <Renderer/RenderFrameOptions.h>
#include <algorithm>
#include <cmath>
#include <vector>

NAMESPACE_START
namespace {

// 同一张图集保持透明粒子的全局深度顺序，同时允许合批。编号从左下角起。
enum class Sprite { Rain, Snow, Ice, Leaf, Gust, Flake, Seed, Maple };

struct Field {
    WeatherKind kind;
    unsigned count;
    float radius;
    float fallSpeed;
    float windResponse;
    glm::vec2 size;
    glm::vec4 tint;
    Sprite sprite;
};

const Field fields[] = {
    {WeatherKind::Rain, 6600, 15.f, 18.f, .65f, {.043f, .39f}, {.82f, 1.16f, 1.48f, .49f}, Sprite::Rain},
    {WeatherKind::Snow, 4300, 14.f, 1.5f, .84f, {.095f, .095f}, {1.5f, 1.75f, 2.f, .88f}, Sprite::Snow},
    {WeatherKind::Hail, 2350, 13.f, 13.f, .35f, {.073f, .117f}, {1.1f, 1.5f, 1.88f, .94f}, Sprite::Ice},
    {WeatherKind::Leaves, 820, 15.f, .84f, 1.f, {.31f, .21f}, {1.32f, 1.14f, .55f, .96f}, Sprite::Leaf},
    {WeatherKind::Gusts, 135, 16.f, .12f, 1.4f, {.14f, 1.28f}, {1.f, 1.27f, 1.38f, .14f}, Sprite::Gust}
};

struct FieldSample {
    glm::vec3 seed;
    float speed;
    float variation;
};

// 只在首次显示天气粒子时生成。每个粒子独立取样，强度只改变使用的前缀长度。
const std::vector<FieldSample>& fieldSamples(std::size_t index) {
    static const auto samples = [] {
        std::array<std::vector<FieldSample>, std::size(fields)> result;
        for (std::size_t j = 0; j < result.size(); ++j) {
            const auto& field = fields[j];
            auto& table = result[j];
            table.resize(field.count * WeatherControls::maxStrength);
            for (unsigned i = 0; i < table.size(); ++i) {
                ParticleRandom random{i ^ ((unsigned(field.sprite) + 1) * 0x85ebca6bu)};
                table[i] = {{random.unit(), random.unit(), random.unit()}, .75f + .5f * random.unit(), random.unit()};
            }
        }
        return result;
    }();
    return samples[index];
}

void style(Billboard& p, const Field& field, float variation, float phase) {
    Sprite sprite = field.sprite;
    p.color = field.tint;
    p.size = field.size * (.58f + variation * .84f);
    p.alignment = BillboardAlignment::Velocity;
    p.softness = .12f;
    switch (field.sprite) {
    case Sprite::Snow:
        if (variation > .78f) sprite = Sprite::Flake;
        p.rotation = phase;
        p.size.x *= .75f + .25f * std::cos(phase);
        break;
    case Sprite::Leaf:
        p.rotation = phase;
        p.size.y *= .18f + .82f * std::abs(std::sin(phase));
        if (variation > .78f) sprite = Sprite::Maple;
        else if (variation < .36f) sprite = Sprite::Seed;
        break;
    case Sprite::Ice:
        p.rotation = .14f * std::sin(phase);
        break;
    default: break;
    }
    const int tile = int(sprite);
    p.uvRect = {.25f * (tile % 4), .5f * (tile / 4), .25f, .5f};
}

// 在世界空间平铺固定随机样本，只保留离相机最近的周期副本。
// 相机移动不拖着雨幕走。球壳内先渐隐，跨周期替换时两侧均不可见。
glm::vec2 horizontalWind(float strength) {
    return glm::vec2(1.f, .27f) * (1.15f + 7.85f * strength);
}

void sampleField(std::size_t index, double time, glm::dvec3 eye, const WeatherControls& controls, glm::vec2 wind,
    const std::shared_ptr<Texture2D>& atlas, Billboards& out) {
    const auto& field = fields[index];
    const auto& samples = fieldSamples(index);
    const auto count = unsigned(field.count * controls.strength);
    time *= controls.speed;
    const float r = field.radius;
    const auto drift = wind * field.windResponse;
    const bool floating = field.kind == WeatherKind::Snow || field.kind == WeatherKind::Leaves;
    const glm::vec3 velocity(drift.x, -field.fallSpeed, drift.y);
    const double period = 2. * r;
    for (unsigned i = 0; i < count; ++i) {
        const auto& [seed, speed, variation] = samples[i];
        const float phase = field.kind == WeatherKind::Rain ? 0.f :
            float(std::fmod(time * (1.3 + speed) + seed.z * 12., glm::two_pi<double>()));
        const glm::vec3 flow = velocity * speed;
        auto pos = glm::dvec3(seed) * period + time * glm::dvec3(flow);
        if (floating) {
            const float sway = field.kind == WeatherKind::Leaves ? 1.15f : .32f;
            pos += glm::dvec3(std::sin(phase), .55 * std::cos(phase), std::cos(phase)) * double(sway);
        }
        const auto offset = pos - eye;
        const glm::vec3 delta = offset - glm::round(offset / period) * period;
        const float distance = glm::length(delta);
        if (distance >= r || distance <= .65f) continue;
        auto& p = out.emplace_back();
        style(p, field, variation, phase);
        p.center = glm::vec3(eye) + delta;
        p.velocity = flow * controls.speed;
        p.size *= controls.size;
        p.atlas = atlas;
        p.precipitation = field.kind == WeatherKind::Rain || field.kind == WeatherKind::Snow ||
            field.kind == WeatherKind::Hail;
        p.color.a *= glm::smoothstep(.65f, 2.6f, distance) * (1.f - glm::smoothstep(.63f * r, r, distance));
    }
}
} // 匿名命名空间

void Weather::advanceSurface(SurfaceWeather& surface, double elapsed) const {
    const float rain = strength(WeatherKind::Rain);
    const float snow = strength(WeatherKind::Snow);
    const auto& wetLayer = layers_[unsigned(WeatherKind::WetGround)];
    const auto& snowLayer = layers_[unsigned(WeatherKind::SnowCover)];
    const float dt = elapsed > 0. && std::isfinite(elapsed) ? float(elapsed) : 0.f;
    const auto advance = [dt](float value, const WeatherControls& layer, float precipitation) {
        const float limit = std::min(layer.strength, 1.f);
        if (!layer.automatic) return limit;
        const float rate = precipitation > 0.f ? precipitation / layer.accumulationSeconds : -1.f / layer.clearingSeconds;
        return std::clamp(value + dt * rate, 0.f, limit);
    };
    surface.shelterParticles = rain > 0.f || snow > 0.f || has(WeatherKind::Hail);
    surface.snowSlopeDegrees = snowLayer.slopeDegrees;
    surface.snow = advance(surface.snow, snowLayer, snow);
    surface.wetness = advance(surface.wetness, wetLayer, rain);
    // 降水停止时立即停涟漪，水坑随地面慢慢干燥。手动模式可直接限定水坑面积。
    surface.puddles = wetLayer.puddles * (wetLayer.automatic ?
        glm::smoothstep(.40f, 1.f, surface.wetness) : surface.wetness);
    surface.rippleStrength = wetLayer.rippleStrength * std::min(1.f, rain);
}

bool Weather::hasAtmosphere() const {
    return has(WeatherKind::Fog) || has(WeatherKind::Overcast) || has(WeatherKind::SnowMist);
}

void Weather::applyToFrame(RenderFrameOptions& frame, const SurfaceWeather& surface) const {
    if (has(WeatherKind::Wind)) {
        // 与粒子使用同一水平风向。植被弯曲有上限，避免强风下树冠过量剪切。
        const auto wind = horizontalWind(strength(WeatherKind::Wind));
        frame.vegetationWind = glm::normalize(wind) * (1.f + .1f * (wind.x - horizontalWind(0.f).x));
    }
    if (surface.active()) frame.surfaceWeather = surface;
    // 只在项目没有自己的 SSR 时借用临时帧设置。待水坑干涸后不再请求反射阶段。
    if (surface.puddles > 0.f && layers_[unsigned(WeatherKind::WetGround)].reflectPuddles &&
        !frame.screenSpaceReflection.enabled) {
        frame.screenSpaceReflection.enabled = true;
        frame.screenSpaceReflection.maxDistance = 35.f;
        frame.screenSpaceReflection.thickness = .22f;
    }
    if (!hasAtmosphere()) return;
    const bool storm = has(WeatherKind::Overcast);
    const float cloud = strength(WeatherKind::Overcast);
    const float snow = strength(WeatherKind::SnowMist);
    const float mist = strength(WeatherKind::Fog);
    const bool fog = has(WeatherKind::Fog);
    auto& medium = frame.analyticFog;
    medium.enabled = true;
    medium.color = storm ? glm::vec3(.29f, .405f, .54f) : glm::vec3(.69f, .81f, .95f);
    medium.extinction = (std::max)({.027f * mist, .005f * cloud, .0038f * snow});
    medium.referenceHeight = 4.f;
    medium.maxDistance = 420.f;
    medium.heightFalloff = fog ? .059f : .016f;
    const float weight = (std::min)(1.f, (std::max)({mist, cloud, snow}));
    frame.sceneSunScale *= glm::mix(1.f, storm ? .26f : .54f, weight);
    frame.outdoorOvercast = weight * (storm ? .96f : .50f);
    auto& grade = frame.display.grade;
    grade.enabled = true;
    const auto tint = storm ? glm::vec3(.66f, .78f, .94f) : glm::vec3(.86f, .94f, 1.f);
    grade.whiteBalance *= glm::mix(glm::vec3(1.f), tint, weight);
    grade.contrast *= glm::mix(1.f, storm ? 1.12f : .97f, weight);
}

std::size_t Weather::particleBudget() const {
    std::size_t total = 0;
    for (const auto& field : fields)
        total += unsigned(field.count * strength(field.kind));
    return total;
}

void Weather::append(double seconds, const glm::vec3& eye, const std::shared_ptr<Texture2D>& atlas, Billboards& out) const {
    for (std::size_t i = 0; i < std::size(fields); ++i) {
        const auto kind = fields[i].kind;
        if (has(kind)) sampleField(i, seconds, eye, layers_[unsigned(kind)], horizontalWind(strength(WeatherKind::Wind)), atlas, out);
    }
}

NAMESPACE_END
