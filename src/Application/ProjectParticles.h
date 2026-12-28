#pragma once
#include "Weather.h"
#include <cstdint>
#include <iosfwd>
#include <string>

NAMESPACE_START

class AssetManager;

enum class EmissionShape { Point, Box, Sphere, Cone, Ring };

struct ParticleEmitter {
    std::uint32_t seed = 1;
    EmissionShape shape = EmissionShape::Box;
    BillboardBlend blend = BillboardBlend::Additive;
    BillboardAlignment alignment = BillboardAlignment::Camera;
    glm::vec3 extent{1.f}; // 盒半宽、椭球半轴，环形为 XZ 半轴及 Y 半高，单位米。
    unsigned outlets = 0; // 环形等距发射点数，零为连续环。环形初速按切向、向上、径向分解。
    glm::vec3 velocity{0.f, 1.f, 0.f};
    glm::vec3 gravity{};
    float coneDegrees = 20.f; // 半角，以初速度为轴。
    float rate = 24.f;
    float lifetime = 2.f;
    float spin = 0.f; // 弧度每秒。
    float softness = .2f;
    glm::vec2 startSize{.08f}, endSize{.15f};
    glm::vec4 startColor{4.f, 2.f, .5f, .8f}, endColor{1.f, .3f, .05f, 0.f};
    glm::ivec2 grid{1};
    std::string atlasPath;
};

// 发射参数在节点局部空间定义。资源由资产管理器取得，复制节点只共享不可变快照。
struct ParticleSource {
    ParticleEmitter settings;
    std::shared_ptr<Texture2D> atlas;
    std::size_t capacity() const;
};

// 一个实例只挂一个发射器或天气分量。无效果的普通组只控制子树可见性。
struct NodeEffect {
    WeatherKind weather = WeatherKind::None;
    WeatherControls controls;
    std::shared_ptr<const ParticleSource> emitter;

    const char* tag() const;
    bool read(std::istream& in, AssetManager& assets, const std::string& type);
    void write(std::ostream& out) const;
};

NAMESPACE_END
