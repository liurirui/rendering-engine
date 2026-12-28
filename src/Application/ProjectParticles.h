#pragma once
#include <Renderer/Billboard.h>
#include <cstdint>
#include <iosfwd>
#include <string>

NAMESPACE_START

class AssetManager;
class EditHistory;
class Scene;

enum class EmissionShape { Point, Box, Sphere, Cone };

struct ParticleEmitter {
    bool enabled = true;
    std::uint32_t seed = 1;
    EmissionShape shape = EmissionShape::Box;
    BillboardBlend blend = BillboardBlend::Additive;
    BillboardAlignment alignment = BillboardAlignment::Camera;
    glm::vec3 origin{};
    glm::vec3 extent{1.f}; // 盒半宽或椭球半轴，米。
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

// 按绝对场景时间求值，预热一个寿命。每个出生编号对应固定随机序列，回放不依赖帧率。
class ProjectParticles {
public:
    using Emitters = std::vector<ParticleEmitter>;
    static constexpr std::size_t maxEmitters = 32;
    static constexpr std::size_t maxParticles = 16384;

    ProjectParticles(Scene& scene, EditHistory& history, AssetManager& assets)
        : scene_(scene), history_(history), assets_(assets) {}
    const Emitters& emitters() const { return state_.emitters; }
    std::uint64_t revision() const { return revision_; }
    bool edit(Emitters values);
    void sample(double seconds);
    void write(std::ostream& out) const;

private:
    friend class ProjectDocument;
    struct State {
        Emitters emitters;
        std::vector<std::shared_ptr<Texture2D>> atlases;
    };
    class Change;
    State read(std::istream& in) const;
    bool prepare(State& candidate) const;
    void publish(State state);
    Scene& scene_;
    EditHistory& history_;
    AssetManager& assets_;
    State state_;
    std::uint64_t revision_ = 0;
    double time_ = 0.;
};

NAMESPACE_END
