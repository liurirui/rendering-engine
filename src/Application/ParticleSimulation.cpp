#include "ProjectParticles.h"
#include <Scene/Scene.h>
#include <algorithm>
#include <cmath>
#include <glm/gtc/constants.hpp>

NAMESPACE_START
namespace {

// 同一粒子内依次取样。每个出生编号独立初始化，增删其他发射器不会改变轨迹。
struct Random {
    std::uint32_t state;
    float unit() {
        std::uint32_t x = state += 0x9e3779b9u;
        x = (x ^ (x >> 16)) * 0x7feb352du;
        x = (x ^ (x >> 15)) * 0x846ca68bu;
        return float((x ^ (x >> 16)) >> 8) / 16777216.f;
    }
    glm::vec3 direction(float minCosine) {
        const float c = glm::mix(minCosine, 1.f, unit());
        const float r = std::sqrt((std::max)(0.f, 1.f - c*c));
        const float phi = glm::two_pi<float>() * unit();
        return {r * std::cos(phi), r * std::sin(phi), c};
    }
};

void spawn(const ParticleEmitter& e, Random& random, Billboard& p) {
    p.center = e.origin;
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

void append(const ParticleEmitter& e, const std::shared_ptr<Texture2D>& atlas, double time, Billboards& out) {
    const double births = time * e.rate;
    const auto newest = static_cast<std::uint64_t>(births);
    const double fraction = births - double(newest);
    const int frames = e.grid.x * e.grid.y;
    for (std::uint32_t i = 0; ; ++i) {
        const float age = static_cast<float>((fraction + i) / e.rate);
        if (age >= e.lifetime) break;
        const auto number = static_cast<std::uint32_t>(newest) - i;
        Random random{number ^ (e.seed * 0x85ebca6bu)};
        auto& p = out.emplace_back();
        spawn(e, random, p);
        p.center += p.velocity * age + e.gravity * (.5f * age * age);
        p.velocity += e.gravity * age;
        const float t = age / e.lifetime;
        p.rotation = e.spin * age;
        p.size = glm::mix(e.startSize, e.endSize, t);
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

void ProjectParticles::sample(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0. || seconds > 1e12) return;
    time_ = seconds;
    std::size_t count = 0;
    for (const auto& e : state_.emitters)
        if (e.enabled) count += static_cast<std::size_t>(std::ceil(double(e.lifetime) * e.rate));
    if (!count) {
        scene_.setBillboards({});
        return;
    }
    auto frame = std::make_shared<Billboards>();
    frame->reserve(count);
    for (std::size_t i = 0; i < state_.emitters.size(); ++i) {
        const auto& e = state_.emitters[i];
        if (e.enabled) append(e, state_.atlases[i], seconds, *frame);
    }
    scene_.setBillboards(std::move(frame));
}

NAMESPACE_END
