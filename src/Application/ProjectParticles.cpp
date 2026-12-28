#include "ProjectParticles.h"
#include "EditHistory.h"
#include "ProjectText.h"
#include <Assets/AssetManager.h>
#include <Scene/Scene.h>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <ostream>
#include <type_traits>

NAMESPACE_START
namespace {

bool valid(const ParticleEmitter& e) {
    const auto range = [](float v, float lo, float hi) { return v >= lo && v <= hi; };
    const auto inside = [](const auto& v, float lo, float hi) {
        for (int i = 0; i < v.length(); ++i) if (!(v[i] >= lo && v[i] <= hi)) return false;
        return true;
    };
    return unsigned(e.shape) <= unsigned(EmissionShape::Cone) &&
        unsigned(e.blend) <= unsigned(BillboardBlend::Additive) &&
        unsigned(e.alignment) <= unsigned(BillboardAlignment::Velocity) &&
        inside(e.origin, -1e6f, 1e6f) && inside(e.extent, 0.f, 1e4f) &&
        inside(e.velocity, -1e4f, 1e4f) && inside(e.gravity, -1e4f, 1e4f) &&
        (e.shape != EmissionShape::Cone || glm::length(e.velocity) > 1e-5f) &&
        range(e.coneDegrees, 0.f, 180.f) && range(e.spin, -1e4f, 1e4f) &&
        range(e.rate, .01f, 16384.f) && range(e.lifetime, .01f, 120.f) && range(e.softness, 0.f, 1e3f) &&
        inside(e.startSize, 0.f, 1e3f) && inside(e.endSize, 0.f, 1e3f) &&
        inside(e.startColor, 0.f, 1024.f) && inside(e.endColor, 0.f, 1024.f) &&
        e.startColor.a <= 1.f && e.endColor.a <= 1.f && inside(e.grid, 1.f, 256.f) &&
        (e.atlasPath.empty() ? e.grid == glm::ivec2(1) : project_text::validId(e.atlasPath));
}

// 同一份字段顺序用于读取和保存，颜色在线性空间往返。
template<class E, class Field>
void fields(E& e, Field visit) {
    auto vector = [&](auto& v) { for (int i = 0; i < v.length(); ++i) visit(v[i]); };
    visit(e.seed);
    visit(e.rate);
    visit(e.lifetime);
    vector(e.origin);
    vector(e.extent);
    vector(e.velocity);
    vector(e.gravity);
    visit(e.coneDegrees);
    visit(e.spin);
    visit(e.softness);
    vector(e.startSize);
    vector(e.endSize);
    vector(e.startColor);
    vector(e.endColor);
    vector(e.grid);
}
} // 匿名命名空间

bool ProjectParticles::prepare(State& candidate) const {
    if (candidate.emitters.size() > maxEmitters) return false;
    std::size_t count = 0;
    for (const auto& e : candidate.emitters) {
        if (!valid(e)) return false;
        count += static_cast<std::size_t>(std::ceil(double(e.rate) * e.lifetime));
        if (count > maxParticles) return false;
    }
    for (const auto& e : candidate.emitters) {
        auto atlas = e.atlasPath.empty() ? nullptr : assets_.loadTexture2D(e.atlasPath, true);
        if (!e.atlasPath.empty() && !atlas) return false;
        candidate.atlases.push_back(std::move(atlas));
    }
    return true;
}

ProjectParticles::State ProjectParticles::read(std::istream& in) const {
    using namespace project_text;
    State candidate;
    in >> std::ws;
    if (in.peek() != 'p') return candidate;
    expect(in, "particles");
    check(number(in) == 1);
    const auto count = number(in);
    check(count <= maxEmitters);
    for (std::size_t i = 0; i < count; ++i) {
        expect(in, "emitter");
        auto& e = candidate.emitters.emplace_back();
        const auto enabled = number<unsigned>(in);
        check(enabled <= 1);
        e.enabled = enabled != 0;
        e.shape = static_cast<EmissionShape>(number<int>(in));
        e.blend = static_cast<BillboardBlend>(number<int>(in));
        e.alignment = static_cast<BillboardAlignment>(number<int>(in));
        fields(e, [&](auto& value) { value = number<std::decay_t<decltype(value)>>(in); });
        in >> std::ws;
        check(in.peek() == '"' && bool(in >> std::quoted(e.atlasPath)));
    }
    check(prepare(candidate));
    return candidate;
}

void ProjectParticles::write(std::ostream& out) const {
    if (state_.emitters.empty()) return;
    const auto precision = out.precision(std::numeric_limits<float>::max_digits10);
    out << "particles 1 " << state_.emitters.size() << '\n';
    for (const auto& e : state_.emitters) {
        out << "emitter " << int(e.enabled) << ' ' << int(e.shape) << ' ' << int(e.blend) << ' ' << int(e.alignment);
        fields(e, [&](auto value) { out << ' ' << value; });
        out << ' ' << std::quoted(e.atlasPath) << '\n';
    }
    out.precision(precision);
}

void ProjectParticles::publish(State state) {
    state_ = std::move(state);
    ++revision_;
    sample(time_);
}

class ProjectParticles::Change final : public EditCommand {
public:
    Change(ProjectParticles& owner, State next) : owner_(owner), before_(owner.state_), after_(std::move(next)) {}
    bool apply(Scene&) override { owner_.publish(after_); return true; }
    bool revert(Scene&) override { owner_.publish(before_); return true; }
private:
    ProjectParticles& owner_;
    State before_, after_;
};

bool ProjectParticles::edit(Emitters values) {
    State candidate{std::move(values), {}};
    if (!prepare(candidate)) return false;
    return history_.execute(scene_, std::make_unique<Change>(*this, std::move(candidate)));
}

NAMESPACE_END
