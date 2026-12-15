#include "ProjectCameras.h"
#include "ProjectText.h"

#include <Assets/AssetIdentity.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

NAMESPACE_START

namespace {
using namespace project_text;
constexpr std::size_t limit = 64;

bool valid(const Camera& camera) {
    if (!(camera.verticalFov() > 0.f && camera.verticalFov() < 180.f) || !(std::abs(camera.pitch()) < 90.f) ||
        !std::isfinite(camera.yaw()) || !(glm::length(camera.worldUp()) > 0.f)) return false;
    const auto matrix = camera.getView(1.f).viewProjection();
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            if (!std::isfinite(matrix[i][j])) return false;
    return true;
}

bool sameView(const Camera& a, const Camera& b) {
    return a.position() == b.position() && a.worldUp() == b.worldUp() && a.yaw() == b.yaw() &&
        a.pitch() == b.pitch() && a.verticalFov() == b.verticalFov();
}

void writePose(std::ostream& out, const Camera& camera) {
    check(valid(camera));
    const auto p = camera.position(), up = camera.worldUp();
    out << ' ' << p.x << ' ' << p.y << ' ' << p.z << ' ' << up.x << ' ' << up.y << ' ' << up.z
        << ' ' << camera.yaw() << ' ' << camera.pitch() << ' ' << camera.verticalFov() << '\n';
}

Camera readPose(std::istream& in) {
    const glm::vec3 p{number<float>(in), number<float>(in), number<float>(in)};
    const glm::vec3 up{number<float>(in), number<float>(in), number<float>(in)};
    const float yaw = number<float>(in), pitch = number<float>(in);
    Camera camera(p, up, yaw, pitch);
    camera.setVerticalFov(number<float>(in));
    check(valid(camera));
    return camera;
}
}

// 机位表仅由这组命令写入，打开新项目会清空历史。自由飞行不占历史，撤销时还原切换前的取景。
struct ProjectCameras::Command final : EditCommand {
    ProjectCameras& owner;
    State before, after;
    Command(ProjectCameras& value, State next) : owner(value), before(value.state_), after(std::move(next)) {
        before.live = *owner.camera_;
    }
    bool apply(Scene& scene) override {
        if (&scene != &owner.scene_) return false;
        owner.publish(after);
        return true;
    }
    bool revert(Scene& scene) override {
        if (&scene != &owner.scene_) return false;
        owner.publish(before);
        return true;
    }
};

void ProjectCameras::bind(Camera& camera, const Camera* secondView) {
    if (camera_) throw std::logic_error("Camera already bound");
    initial_.live = camera;
    initial_.active = newPersistentId();
    initial_.views.push_back({initial_.active, camera});
    if (secondView && valid(*secondView)) initial_.views.push_back({newPersistentId(), *secondView});
    camera_ = &camera;
    if (state_.views.empty()) state_ = initial_;
    else camera = state_.live;
}

void ProjectCameras::publish(State state) {
    state_ = std::move(state);
    if (camera_) *camera_ = state_.live;
}

bool ProjectCameras::commit(State next) {
    if (!camera_ || !valid(*camera_) || history_.previewing()) return false;
    return history_.execute(scene_, std::make_unique<Command>(*this, std::move(next)));
}

bool ProjectCameras::add() {
    if (!camera_ || views().size() >= limit) return false;
    auto next = state_;
    next.active = newPersistentId();
    next.live = *camera_;
    next.views.push_back({next.active, next.live});
    return commit(std::move(next));
}

bool ProjectCameras::update() {
    if (!camera_) return false;
    auto next = state_;
    for (auto& view : next.views) {
        if (view.id != next.active) continue;
        if (sameView(view.pose, *camera_)) return true;
        view.pose = next.live = *camera_;
        return commit(std::move(next));
    }
    return false;
}

bool ProjectCameras::select(const std::string& id) {
    if (!camera_) return false;
    for (const auto& view : views()) {
        if (view.id != id) continue;
        if (id == active() && sameView(view.pose, *camera_)) return true;
        auto next = state_;
        next.active = id;
        next.live = view.pose;
        return commit(std::move(next));
    }
    return false;
}

void ProjectCameras::write(std::ostream& out) const {
    out << "cameras 1 " << views().size() << '\n' << std::setprecision(std::numeric_limits<float>::max_digits10);
    if (views().empty()) return;
    out << "view " << std::quoted(active());
    writePose(out, camera_ ? *camera_ : state_.live);
    for (const auto& view : views()) {
        out << "camera " << std::quoted(view.id);
        writePose(out, view.pose);
    }
}

ProjectCameras::State ProjectCameras::read(std::istream& in, bool present) const {
    if (!present) return initial_;
    expect(in, "cameras");
    check(number(in) == 1);
    const auto count = number(in);
    check(count <= limit);
    if (!count) return initial_;
    State next;
    expect(in, "view");
    next.active = quotedId(in);
    next.live = readPose(in);
    std::set<std::string> seen;
    for (std::size_t i = 0; i < count; ++i) {
        expect(in, "camera");
        const auto id = quotedId(in);
        check(id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string::npos &&
            seen.insert(id).second);
        next.views.push_back({id, readPose(in)});
    }
    check(seen.count(next.active) != 0);
    return next;
}

NAMESPACE_END
