#include "ProjectDocument.h"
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
    return unsigned(e.shape) <= unsigned(EmissionShape::Ring) && e.outlets <= 256 &&
        unsigned(e.blend) <= unsigned(BillboardBlend::Additive) &&
        unsigned(e.alignment) <= unsigned(BillboardAlignment::Horizontal) &&
        inside(e.extent, 0.f, 1e4f) &&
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
    if (e.shape == EmissionShape::Ring) visit(e.outlets);
    visit(e.seed);
    visit(e.rate);
    visit(e.lifetime);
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

std::size_t ParticleSource::capacity() const {
    return std::size_t(std::ceil(double(settings.lifetime) * settings.rate));
}

static std::shared_ptr<const ParticleSource> prepare(AssetManager& assets, const ParticleEmitter& e) {
    if (!valid(e)) return {};
    auto atlas = e.atlasPath.empty() ? nullptr : assets.loadTexture2D(e.atlasPath, true);
    if (!e.atlasPath.empty() && !atlas) return {};
    return std::make_shared<ParticleSource>(ParticleSource{e, std::move(atlas)});
}

const char* NodeEffect::tag() const {
    if (emitter) return "emitter";
    return isWeather(weather) ? "weather" : "group";
}

bool NodeEffect::read(std::istream& in, AssetManager& assets, const std::string& type) {
    using namespace project_text;
    if (type == "group") return true;
    if (type == "weather") {
        weather = WeatherKind(number<int>(in));
        controls.strength = number<float>(in);
        if (hasWeatherParticles(weather)) {
            controls.speed = number<float>(in);
            controls.size = number<float>(in);
        }
        if (isSurfaceWeather(weather)) {
            const int automatic = number<int>(in);
            if ((automatic != 0 && automatic != 1) || controls.strength > 1.f) return false;
            controls.automatic = automatic != 0;
            controls.accumulationSeconds = number<float>(in);
            controls.clearingSeconds = number<float>(in);
            if (weather == WeatherKind::WetGround) {
                controls.puddles = number<float>(in);
                controls.rippleStrength = number<float>(in);
                const int reflection = number<int>(in);
                if (reflection != 0 && reflection != 1) return false;
                controls.reflectPuddles = reflection != 0;
            } else {
                controls.slopeDegrees = number<float>(in);
            }
        }
        return isWeather(weather) && controls.valid();
    }
    if (type != "emitter") return false;
    ParticleEmitter e;
    e.shape = EmissionShape(number<int>(in));
    e.blend = BillboardBlend(number<int>(in));
    e.alignment = BillboardAlignment(number<int>(in));
    fields(e, [&](auto& value) { value = number<std::decay_t<decltype(value)>>(in); });
    in >> std::ws;
    check(in.peek() == '"' && bool(in >> std::quoted(e.atlasPath)));
    emitter = prepare(assets, e);
    return bool(emitter);
}

void NodeEffect::write(std::ostream& out) const {
    const auto precision = out.precision(std::numeric_limits<float>::max_digits10);
    if (emitter) {
        const auto& e = emitter->settings;
        out << ' ' << int(e.shape) << ' ' << int(e.blend) << ' ' << int(e.alignment);
        fields(e, [&](auto value) { out << ' ' << value; });
        out << ' ' << std::quoted(e.atlasPath);
    } else if (isWeather(weather)) {
        out << ' ' << int(weather) << ' ' << controls.strength;
        if (hasWeatherParticles(weather)) out << ' ' << controls.speed << ' ' << controls.size;
        if (isSurfaceWeather(weather)) {
            out << ' ' << int(controls.automatic) << ' ' << controls.accumulationSeconds << ' ' << controls.clearingSeconds;
            if (weather == WeatherKind::WetGround)
                out << ' ' << controls.puddles << ' ' << controls.rippleStrength << ' ' << int(controls.reflectPuddles);
            else out << ' ' << controls.slopeDegrees;
        }
    }
    out.precision(precision);
}

bool ProjectDocument::withinParticleBudget(const std::vector<Instance>& instances) {
    std::size_t count = 0, capacity = 0;
    for (const auto& item : instances) {
        if (!item.effect.emitter) continue;
        capacity += item.effect.emitter->capacity();
        if (++count > 32 || capacity > 16384) return false;
    }
    return true;
}

SceneNode::Id ProjectDocument::createEmitter(std::string name, glm::vec3 position, const ParticleEmitter& settings) {
    if (!project_text::validId(name) || !glm::all(glm::lessThanEqual(glm::abs(position), glm::vec3(1e6f)))) return 0;
    auto source = prepare(assets_, settings);
    if (!source) return 0;
    auto root = std::make_unique<SceneNode>(name);
    root->getTransform().setLocalPosition(position);
    Instance entry{newPersistentId(), {}, *root};
    entry.group = std::move(name);
    entry.effect.emitter = std::move(source);
    return insertObject(std::move(root), {entry});
}

// 历史按场景节点身份重新定位，不能保留会随复制、删除而失效的实例地址。
class ProjectDocument::EffectChange final : public EditCommand {
public:
    EffectChange(ProjectDocument& doc, SceneNode::Id id, NodeEffect next)
        : document_(doc), id_(id), other_(std::move(next)) {}
    bool apply(Scene& scene) override {
        if (&scene != &document_.scene_ || !scene.findNode(id_)) return false;
        for (auto& item : document_.instances_) {
            if (item.root != id_) continue;
            std::swap(item.effect, other_);
            if (withinParticleBudget(document_.instances_)) return true;
            std::swap(item.effect, other_);
            return false;
        }
        return false;
    }
    bool revert(Scene& scene) override { return apply(scene); }
private:
    ProjectDocument& document_;
    SceneNode::Id id_;
    NodeEffect other_;
};

bool ProjectDocument::editEmitter(SceneNode::Id id, const ParticleEmitter& settings) {
    const auto* current = nodeEffect(id);
    if (!current || !current->emitter) return false;
    NodeEffect next;
    next.emitter = prepare(assets_, settings);
    return next.emitter && history_.execute(scene_, std::make_unique<EffectChange>(*this, id, std::move(next)));
}

bool ProjectDocument::editWeather(SceneNode::Id id, const WeatherControls& controls) {
    const auto* current = nodeEffect(id);
    if (!current || !isWeather(current->weather) || !controls.valid()) return false;
    if (isSurfaceWeather(current->weather) && controls.strength > 1.f) return false;
    auto next = *current;
    next.controls = controls;
    return history_.execute(scene_, std::make_unique<EffectChange>(*this, id, std::move(next)));
}

NAMESPACE_END
