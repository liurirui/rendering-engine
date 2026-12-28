#include "ProjectDocument.h"
#include "ParticleRandom.h"
#include <Assets/AssetManager.h>
#include <Scene/Scene.h>
#include <algorithm>
#include <cmath>
#include <glm/gtc/constants.hpp>

NAMESPACE_START
namespace {

void spawn(const ParticleEmitter& e, ParticleRandom& random, Billboard& p) {
    p.center = glm::vec3(0.f);
    p.velocity = e.velocity * (.85f + .30f * random.unit());
    switch (e.shape) {
    case EmissionShape::Point: break;
    case EmissionShape::Box:
        p.center += e.extent * (glm::vec3{random.unit(), random.unit(), random.unit()} * 2.f - 1.f);
        break;
    case EmissionShape::Sphere: {
        const float radius = std::cbrt(random.unit());
        p.center += e.extent * radius * random.direction(-1.f);
        break;
    }
    case EmissionShape::Ring: {
        float u = random.unit();
        if (e.outlets) u = std::floor(u * e.outlets) / e.outlets;
        const float angle = glm::two_pi<float>() * u;
        const glm::vec3 radial(std::cos(angle), 0.f, std::sin(angle));
        p.center += e.extent * glm::vec3(radial.x, random.unit() * 2.f - 1.f, radial.z);
        const glm::vec3 tangent(-radial.z, 0.f, radial.x);
        p.velocity = tangent * p.velocity.x + glm::vec3(0.f, p.velocity.y, 0.f) + radial * p.velocity.z;
        break;
    }
    case EmissionShape::Cone: {
        const auto axis = glm::normalize(e.velocity);
        const glm::vec3 helper = std::abs(axis.y) > .99f ? glm::vec3(1,0,0) : glm::vec3(0,1,0);
        const auto tangent = glm::normalize(glm::cross(helper, axis));
        const auto direction = random.direction(std::cos(glm::radians(e.coneDegrees)));
        p.velocity = glm::length(p.velocity) * (glm::mat3(tangent, glm::cross(axis, tangent), axis) * direction);
        break;
    }
    }
}

void append(const ParticleEmitter& e, const std::shared_ptr<Texture2D>& atlas, double time, const glm::mat4& world, Billboards& out) {
    // 始终面向相机的精灵只取尺度，水平贴花还要跟随节点的绕 Y 轴旋转。
    const bool horizontal = e.alignment == BillboardAlignment::Horizontal;
    const glm::vec2 scale(glm::length(glm::vec3(world[0])), glm::length(glm::vec3(world[horizontal ? 2 : 1])));
    const float yaw = horizontal ? std::atan2(-world[0].z, world[0].x) : 0.f;
    const double births = time * e.rate;
    const auto newest = static_cast<std::uint64_t>(births);
    const double fraction = births - double(newest);
    const int frames = e.grid.x * e.grid.y;
    for (std::uint32_t i = 0; ; ++i) {
        const float age = static_cast<float>((fraction + i) / e.rate);
        if (age >= e.lifetime) break;
        const auto number = static_cast<std::uint32_t>(newest) - i;
        ParticleRandom random{number ^ (e.seed * 0x85ebca6bu)};
        auto& p = out.emplace_back();
        spawn(e, random, p);
        p.center += p.velocity * age + e.gravity * (.5f * age * age);
        p.velocity += e.gravity * age;
        p.center = glm::vec3(world * glm::vec4(p.center, 1.f));
        p.velocity = glm::mat3(world) * p.velocity;
        const float t = age / e.lifetime;
        p.rotation = yaw + e.spin * age;
        p.size = scale * glm::mix(e.startSize, e.endSize, t);
        p.color = glm::mix(e.startColor, e.endColor, t);
        p.color.a *= glm::smoothstep(0.f, .08f, t) * (1.f - glm::smoothstep(.8f, 1.f, t));
        p.alignment = e.alignment;
        p.blend = e.blend;
        p.softness = e.softness;
        p.atlas = atlas;
        const int frame = (std::min)(int(t * frames), frames - 1);
        const glm::vec2 cell = 1.f / glm::vec2(e.grid);
        p.uvRect = glm::vec4(glm::vec2(frame % e.grid.x, frame / e.grid.x) * cell, cell);
    }
}
} // 匿名命名空间

Weather ProjectDocument::sampleParticles(double seconds, glm::vec3 eye) {
    if (!std::isfinite(seconds) || seconds < 0. || seconds > 1e12) return {};
    const Weather weather = visibleWeather();
    const auto weatherCount = weather.particleBudget();
    std::size_t capacity = weatherCount;
    for (const auto& item : instances_)
        if (item.effect.emitter) capacity += item.effect.emitter->capacity();
    if (!capacity) {
        scene_.setBillboards({});
        return weather;
    }
    auto frame = std::make_shared<Billboards>();
    frame->reserve(capacity);
    for (const auto& item : instances_) {
        const auto& source = item.effect.emitter;
        if (!source) continue;
        const auto* node = scene_.findNode(item.root);
        if (!scene_.isVisibleInHierarchy(node)) continue;
        // 此时场景还未提取，世界矩阵可能仍是上一帧。仅沿可见发射器父链求值。
        glm::mat4 world(1.f);
        for (auto* p = node; p; p = p->getParent()) world = p->getTransform().getLocalMatrix() * world;
        append(source->settings, source->atlas, seconds, world, *frame);
    }
    if (weatherCount) {
        if (!weatherAtlas_) weatherAtlas_ = assets_.loadTexture2D("resources/textures/particles/weather.png", true);
        weather.append(seconds, eye, weatherAtlas_, *frame);
    }
    scene_.setBillboards(frame->empty() ? nullptr : std::move(frame));
    return weather;
}

NAMESPACE_END
