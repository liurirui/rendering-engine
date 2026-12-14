#include "ProjectLighting.h"
#include "ProjectEffects.h"
#include "ProjectRootOrder.h"
#include "ProjectText.h"
#include <Assets/AssetIdentity.h>
#include <Scene/Scene.h>
#include <Renderer/RenderFrameOptions.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <locale>
#include <map>
#include <sstream>

NAMESPACE_START

namespace {
using namespace project_text;
constexpr std::size_t maxObjects = 4096;

bool finite(glm::vec3 v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool validLight(const SceneLight& light) {
    const auto& s = light.directionalShadow;
    return (light.type == LightType::Point || light.type == LightType::Spot || light.type == LightType::Direction) &&
        finite(light.color) && glm::all(glm::greaterThanEqual(light.color, glm::vec3(0.f))) &&
        std::isfinite(light.intensity) && light.intensity >= 0.f && finite(light.direction) &&
        glm::length(glm::dvec3(light.direction)) > 1e-6 &&
        std::isfinite(light.range) && light.range > .01f && finite(light.attenuation) &&
        glm::all(glm::greaterThanEqual(light.attenuation, glm::vec3(0.f))) &&
        (light.attenuationModel == LocalLightAttenuationModel::InverseSquare ||
            (light.attenuationModel == LocalLightAttenuationModel::Legacy && light.attenuation != glm::vec3(0.f))) &&
        light.innerAngle >= 0.f && light.innerAngle <= light.outerAngle && light.outerAngle >= .5f && light.outerAngle <= 85.f &&
        s.width >= 0 && s.height >= 0 && s.width <= 16384 && s.height <= 16384 &&
        std::isfinite(s.extent) && s.extent > 0.f && s.nearPlane > 0.f && s.farPlane > s.nearPlane &&
        std::isfinite(s.farPlane) && std::isfinite(s.maxDistance) && s.maxDistance > 0.f &&
        (s.cascadeCount == 1 || s.cascadeCount == 3 || s.cascadeCount == 4) &&
        s.splitLambda >= 0.f && s.splitLambda <= 1.f && s.cascadeBlendFraction >= 0.f && s.cascadeBlendFraction <= 1.f &&
        (s.filter == DirectionalShadowFilter::Hard || s.filter == DirectionalShadowFilter::PCF3x3 ||
            s.filter == DirectionalShadowFilter::PCF5x5) &&
        std::isfinite(s.constantBiasTexels) && std::isfinite(s.slopeBiasTexels) &&
        s.constantBiasTexels >= 0.f && s.slopeBiasTexels >= 0.f;
}

bool validFog(const FogMedium& fog) {
    if ((fog.shape != FogMediumShape::Box && fog.shape != FogMediumShape::Sphere) ||
        !(fog.extinction >= 0.f && fog.extinction <= 65000.f && fog.noiseStrength >= 0.f && fog.noiseStrength <= 1.f &&
        fog.noiseFrequency >= 0.f && fog.noiseFrequency <= 1024.f) || !finite(fog.scatteringAlbedo) ||
        glm::any(glm::lessThan(fog.scatteringAlbedo, glm::vec3(0.f))) ||
        glm::any(glm::greaterThan(fog.scatteringAlbedo, glm::vec3(1.f)))) return false;
    if (!fog.profile) return true;
    const auto& p = *fog.profile;
    return p.feather >= 0.f && p.feather <= 1.f && finite(p.velocity) && p.ambient >= 0.f && p.ambient <= 1.f;
}

// 同一字段表用于读写和命令的精确状态比较。按字段处理，避免依赖结构体填充和编译器布局。
struct Reader {
    std::istream& in;
    template<class T> void operator()(T& value) { value = number<T>(in); }
    void operator()(bool& value) {
        const auto n = number<unsigned>(in);
        check(n <= 1);
        value = n != 0;
    }
    void operator()(glm::vec3& value) { for (int i = 0; i < 3; ++i) (*this)(value[i]); }
    template<class T> void enumeration(T& value) { value = static_cast<T>(number<int>(in)); }
    template<class T> bool present(std::optional<T>& value) {
        bool exists;
        (*this)(exists);
        if (exists) value.emplace();
        return exists;
    }
};

struct Writer {
    std::ostream& out;
    template<class T> void operator()(T value) { out << ' ' << value; }
    void operator()(glm::vec3 value) { for (int i = 0; i < 3; ++i) (*this)(value[i]); }
    template<class T> void enumeration(T value) { (*this)(static_cast<int>(value)); }
    template<class T> bool present(const std::optional<T>& value) {
        (*this)(value.has_value());
        return value.has_value();
    }
};

template<class IO, class State>
void fields(IO io, State& state) {
    io(state.position);
    io(state.rotation);
    io(state.scale);
    io(state.visible);
    if (io.present(state.light)) {
        auto& l = *state.light;
        io.enumeration(l.type);
        io(l.enabled);
        io(l.color);
        io(l.intensity);
        io(l.direction);
        io(l.range);
        io.enumeration(l.attenuationModel);
        io(l.attenuation);
        io(l.innerAngle);
        io(l.outerAngle);
        io(l.castShadows);
        auto& s = l.directionalShadow;
        io(s.width);
        io(s.height);
        io(s.extent);
        io(s.nearPlane);
        io(s.farPlane);
        io(s.fitCamera);
        io(s.maxDistance);
        io(s.cascadeCount);
        io(s.splitLambda);
        io(s.cascadeBlendFraction);
        io(s.visualizeCascades);
        io.enumeration(s.filter);
        io(s.constantBiasTexels);
        io(s.slopeBiasTexels);
    }
    if (io.present(state.fog)) {
        auto& f = *state.fog;
        io.enumeration(f.shape);
        io(f.extinction);
        io(f.scatteringAlbedo);
        io(f.noiseStrength);
        io(f.noiseFrequency);
        if (io.present(f.profile)) {
            io(f.profile->feather);
            io(f.profile->velocity);
            io(f.profile->ambient);
        }
    }
}

std::string encode(const LightingState& state) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<float>::max_digits10);
    fields(Writer{out}, state);
    return out.str();
}

const char* defaultName(const LightingState& value) {
    if (!value.light) return value.fog->shape == FogMediumShape::Box ? "Box fog" : "Sphere fog";
    if (value.light->type == LightType::Direction) return "Directional Light";
    return value.light->type == LightType::Point ? "Point Light" : "Spot Light";
}
}

void enableLocalFog(RenderFrameOptions& options) {
    if (!options.froxelFog.enabled && !options.analyticFog.enabled) options.analyticFog.extinction = 0.f;
    options.froxelFog.enabled = true;
    options.froxelFog.localLighting.enabled = true;
    options.froxelFog.directionalLighting.enabled = true;
}

LightingState LightingState::capture(const SceneNode& node) {
    const auto& transform = node.getTransform();
    return {transform.localPosition(), transform.localRotation(), transform.localScale(),
        node.isVisibleSelf(), node.getLight(), node.getFogMedium()};
}

void LightingState::preview(SceneNode& node) const {
    auto& transform = node.getTransform();
    transform.setLocalPosition(position);
    transform.setLocalRotation(rotation);
    transform.setLocalScale(scale);
    node.setVisible(visible);
    node.setLight(light);
    node.setFogMedium(fog);
}

bool LightingState::valid() const {
    return finite(position) && finite(rotation) && finite(scale) &&
        glm::all(glm::greaterThan(glm::abs(scale), glm::vec3(1.e-6f))) &&
        (!light || validLight(*light)) && (!fog || validFog(*fog));
}

bool LightingState::operator==(const LightingState& other) const { return encode(*this) == encode(other); }

// 独立节点移除后由目标持有，撤销挂回原节点。灯体网格仍属于预设，移除只清除其照明组件。
struct ProjectLighting::Target {
    std::string key;
    SceneNode::Id id;
    std::optional<LightingState> preset;
    std::unique_ptr<SceneNode> detached;
    bool hasGeometry = false;

    Target(SceneNode& node) : key("preset/" + node.GetName()), id(node.getId()),
        preset(LightingState::capture(node)), hasGeometry(!node.getMeshes().empty()) {}

    Target(std::string persistentId, const LightingState& initial) : key(std::move(persistentId)),
        detached(std::make_unique<SceneNode>(defaultName(initial))) {
        id = detached->getId();
        initial.preview(*detached);
    }

    bool matches(const Scene& scene) const {
        const auto* node = scene.findNode(id);
        if (detached) return !node && !hasGeometry;
        return node && node->getParent() && !node->getParent()->getParent() &&
            node->getChildren().empty() && hasGeometry == !node->getMeshes().empty() &&
            (!preset || key == "preset/" + node->GetName());
    }

    bool accepts(const std::optional<LightingState>& value) const {
        if (!value) return !hasGeometry;
        if (!value->valid() || (!hasGeometry && !value->light && !value->fog)) return false;
        if (!preset) return bool(value->light) != bool(value->fog);
        return (!value->light || (preset->light && preset->light->type == value->light->type)) &&
            (!value->fog || preset->fog.has_value());
    }
};

struct ProjectLighting::Command final : EditCommand {
    ProjectLighting& owner;
    std::shared_ptr<Target> target;
    std::optional<LightingState> before, after;
    std::uint64_t gesture;
    ProjectRootOrder order;
    std::unique_ptr<EditCommand> fogSwitch;

    Command(ProjectLighting& document, std::shared_ptr<Target> item, std::optional<LightingState> from,
        std::optional<LightingState> to, std::uint64_t serial = 0)
        : owner(document), target(std::move(item)), before(from), after(to), gesture(serial) {}

    bool replace(Scene& scene, const std::optional<LightingState>& expected, const std::optional<LightingState>& next) {
        if (&owner.scene_ != &scene || !target->matches(scene) || !target->accepts(next)) return false;
        auto* node = scene.findNode(target->id);
        if (bool(node) != expected.has_value() || (node && !(LightingState::capture(*node) == *expected))) return false;
        if (!next) {
            // 光源也占普通根序中的位置，不能只按下一盏灯复位。
            if (!order.remember(*node)) return false;
            target->detached = scene.detach(node);
            return bool(target->detached);
        }
        if (!node) {
            // 外部可以直接拆卸或改挂其他灯。先核对灯序依据，失败时保留原命令供重试。
            for (const auto& item : owner.targets_) if (!item->matches(scene)) return false;
            SceneNode* sibling;
            if (!order.resolve(scene, sibling)) return false;
            node = target->detached.get();
            if (!scene.attach(std::move(target->detached))) return false;
            if (sibling && !scene.moveBefore(*node, *sibling)) {
                target->detached = scene.detach(node);
                return false;
            }
        }
        next->preview(*node);
        return true;
    }
    // 新建雾时可能同时开启散射。绑定在文档存活期间不变，节点通过后再交换已准备的设置。
    bool apply(Scene& scene) override {
        return replace(scene, before, after) && (!fogSwitch || fogSwitch->apply(scene));
    }
    bool revert(Scene& scene) override {
        return replace(scene, after, before) && (!fogSwitch || fogSwitch->revert(scene));
    }
    bool absorb(EditCommand& next) noexcept override {
        auto* change = dynamic_cast<Command*>(&next);
        if (!gesture || !change || target != change->target || change->gesture != gesture) return false;
        after = change->after;
        return true;
    }
};

ProjectLighting::ProjectLighting(Scene& scene, EditHistory& history, ProjectEffects& effects)
    : scene_(scene), history_(history), effects_(effects) {
    for (const auto& node : scene.getRootChildren()) {
        if (node->getLight() || node->getFogMedium()) targets_.push_back(std::make_shared<Target>(*node));
    }
}

std::shared_ptr<ProjectLighting::Target> ProjectLighting::find(SceneNode::Id id) const {
    for (const auto& item : targets_)
        if (item->id == id && !item->detached && item->matches(scene_)) return item;
    return {};
}

bool ProjectLighting::owns(SceneNode::Id id) const { return bool(find(id)); }

SceneNode::Id ProjectLighting::add(const LightingState& value) {
    if (history_.previewing() || !value.valid() || bool(value.light) == bool(value.fog)) return 0;
    // 已移除且不再被历史持有的新增节点无需长期保留。
    targets_.erase(std::remove_if(targets_.begin(), targets_.end(), [](const auto& item) {
        return !item->preset && item->detached && item.use_count() == 1;
    }), targets_.end());
    if (targets_.size() >= maxObjects) return 0;
    auto target = std::make_shared<Target>(newPersistentId(), value);
    auto command = std::make_unique<Command>(*this, target, std::nullopt, value);
    if (value.fog) command->fogSwitch = effects_.enableFogCommand();
    targets_.push_back(target);
    if (history_.execute(scene_, std::move(command))) return target->id;
    targets_.pop_back();
    return 0;
}

bool ProjectLighting::remove(SceneNode::Id id) {
    const auto item = find(id);
    if (history_.previewing() || !item) return false;
    const auto old = LightingState::capture(*scene_.findNode(id));
    if (!old.light && !old.fog) return false;
    std::optional<LightingState> next;
    if (item->hasGeometry) {
        next = old;
        next->light.reset();
        next->fog.reset();
    }
    return history_.execute(scene_, std::make_unique<Command>(*this, item, old, next));
}

bool ProjectLighting::preview(SceneNode::Id id, const LightingState& next) {
    const auto target = find(id);
    if (!target || !target->accepts(next)) return false;
    auto& node = *scene_.findNode(id);
    const auto before = LightingState::capture(node);
    if (preview_ && (preview_->id != id || !(preview_->current == before))) return false;
    if (!preview_) {
        if (!history_.beginPreview()) return false;
        preview_ = Preview{id, before, next};
    }
    preview_->current = next;
    next.preview(node);
    return true;
}

bool ProjectLighting::finishPreview(bool commit) {
    if (!preview_) return false;
    const auto change = *preview_;
    preview_.reset();
    history_.endPreview();
    auto* node = scene_.findNode(change.id);
    if (!node || !(LightingState::capture(*node) == change.current)) return false;
    change.before.preview(*node);
    return !commit || change.before == change.current || edit(change.id, change.before, change.current);
}

bool ProjectLighting::edit(SceneNode::Id id, const LightingState& before,
    const LightingState& after, std::uint64_t gesture) {
    const auto target = find(id);
    if (history_.previewing() || !target || !target->accepts(before) || !target->accepts(after) || before == after ||
        bool(before.fog) != bool(after.fog) || bool(before.light) != bool(after.light) ||
        (before.light && before.light->type != after.light->type)) return false;
    return history_.execute(scene_, std::make_unique<Command>(*this, target, before, after, gesture));
}

void ProjectLighting::write(std::ostream& out) const {
    const auto count = std::count_if(targets_.begin(), targets_.end(), [](const auto& item) {
        return item->preset || !item->detached;
    });
    out << "lighting 1 " << count << '\n';
    for (const auto& target : targets_) {
        check(target->matches(scene_));
        if (!target->preset && target->detached) continue;
        out << std::quoted(target->key) << ' ' << !target->detached;
        if (!target->detached) out << encode(LightingState::capture(*scene_.findNode(target->id)));
        out << '\n';
    }
}

ProjectLighting::Candidate ProjectLighting::read(std::istream& in, bool version3) const {
    Candidate result;
    std::map<std::string, std::size_t> required;
    for (const auto& target : targets_) {
        check(target->matches(scene_));
        if (!target->preset) continue;
        check(required.emplace(target->key, result.targets.size()).second);
        result.targets.push_back(target);
        result.values.push_back(target->preset);
    }
    // 旧文件没有灯雾段，恢复本预设初值，不继承当前会话的修改。
    if (!version3) return result;
    expect(in, "lighting");
    check(number(in) == 1);
    const auto count = number(in);
    check(count <= maxObjects);
    std::map<std::string, bool> added;
    for (std::size_t i = 0; i < count; ++i) {
        auto key = quotedId(in);
        bool present;
        Reader{in}(present);
        std::optional<LightingState> value;
        if (present) fields(Reader{in}, value.emplace());
        const auto slot = required.find(key);
        if (slot != required.end()) {
            check(result.targets[slot->second]->accepts(value));
            result.values[slot->second] = value;
            required.erase(slot);
        } else {
            check(key.size() == 32 && key.find_first_not_of("0123456789abcdef") == std::string::npos &&
                added.emplace(key, true).second && value && value->valid() && bool(value->light) != bool(value->fog));
            result.targets.push_back(std::make_shared<Target>(key, *value));
            result.values.push_back(value);
        }
    }
    check(required.empty());
    return result;
}

std::vector<std::pair<std::string, SceneNode::Id>> ProjectLighting::keys(const Candidate* candidate) const {
    std::vector<std::pair<std::string, SceneNode::Id>> result;
    const auto& targets = candidate ? candidate->targets : targets_;
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (candidate ? !candidate->values[i] : bool(targets[i]->detached)) continue;
        result.emplace_back("lighting/" + targets[i]->key, targets[i]->id);
    }
    return result;
}

bool ProjectLighting::publish(Candidate& candidate, const Scene::Hierarchy& order) {
    for (const auto& target : targets_) if (!target->matches(scene_)) return false;
    // 先挂入可能分配内存的独立节点。若失败则收回本批挂接，旧节点和历史均保持原样。
    std::vector<Target*> attached;
    attached.reserve(candidate.targets.size());
    try {
        for (std::size_t i = 0; i < candidate.targets.size(); ++i) {
            auto& item = *candidate.targets[i];
            if (!item.detached || !candidate.values[i]) continue;
            check(scene_.attach(std::move(item.detached)));
            attached.push_back(&item);
        }
        // 此时新旧灯短暂共存。把将移除的旧灯放到根末尾，换树失败时原序未动。
        auto complete = order;
        for (const auto& old : targets_)
            if (!old->preset && !old->detached) complete.push_back({old->id, 0});
        for (std::size_t i = 0; i < candidate.targets.size(); ++i) {
            const auto& item = *candidate.targets[i];
            if (!candidate.values[i] && !item.detached) complete.push_back({item.id, 0});
        }
        check(scene_.setHierarchy(complete));
    } catch (...) {
        for (auto* item : attached) item->detached = scene_.detach(scene_.findNode(item->id));
        throw;
    }
    for (const auto& old : targets_)
        if (!old->preset && !old->detached) old->detached = scene_.detach(scene_.findNode(old->id));
    for (std::size_t i = 0; i < candidate.targets.size(); ++i) {
        auto& item = *candidate.targets[i];
        auto* node = scene_.findNode(item.id);
        if (candidate.values[i]) candidate.values[i]->preview(*node);
        else if (node) item.detached = scene_.detach(node);
    }
    targets_.swap(candidate.targets);
    return true;
}

NAMESPACE_END
