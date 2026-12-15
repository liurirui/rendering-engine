#include "ViewerScene.h"

#include <Engine/Assets/AssetTypes.h>
#include <Engine/Scene/Scene.h>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>
#include <stdexcept>

namespace realtimerenderingengine {
namespace {

using glm::mat3;
using glm::vec3;

mat3 turn(float degrees, vec3 axis = {0, 1, 0}) {
    return mat3(glm::rotate(glm::mat4(1.f), glm::radians(degrees), axis));
}

// 同材质零件合并为一个可编辑网格。局部坐标以米计，Y 轴向上，所有旋转都是正交变换。
class Part {
public:
    MeshAsset mesh;

    Part(const char* name, vec3 color, float metal, float roughness, vec3 emission = vec3(0)) {
        mesh.name = name;
        mesh.hasNormals = true;
        mesh.material = std::make_shared<MaterialAsset>();
        mesh.material->name = name;
        auto& m = mesh.material->material;
        m.workflow = MaterialWorkflow::MetallicRoughness;
        m.diffuseColor = color;
        m.metallic = metal;
        m.roughness = roughness;
        m.emissiveColor = emission;
    }

    SceneNode* publish(Scene& scene, AssetManager& assets, const char* key, vec3 position, bool cast = true) {
        auto* node = attachViewerMesh(scene, assets, mesh, key, cast);
        if (!node) throw std::runtime_error(std::string("Missing procedural geometry: ") + key);
        node->getTransform().setLocalPosition(position);
        return node;
    }

    void box(vec3 center, vec3 size, mat3 rotation = mat3(1)) {
        const mat3 half = rotation * .5f;
        for (int axis = 0; axis < 3; ++axis) {
            const int u = (axis + 1) % 3, v = (axis + 2) % 3;
            for (float side : {-1.f, 1.f}) {
                const auto a = half[u] * size[u] * side;
                const auto b = half[v] * size[v];
                const auto origin = center + half[axis] * size[axis] * side;
                const auto normal = rotation[axis] * side;
                auto first = vertex(origin - a - b, normal);
                vertex(origin + a - b, normal);
                vertex(origin + a + b, normal);
                vertex(origin - a + b, normal);
                mesh.indices.insert(mesh.indices.end(), {first, first + 1, first + 2, first, first + 2, first + 3});
            }
        }
    }

    // 旋转曲面沿逆时针截面扫掠。闭合圆环和球体使用解析法线，球极只接一个三角形。
    void round(vec3 center, float orbit, float radius, mat3 rotation = mat3(1), int slices = 112) {
        const bool sphere = orbit == 0.f;
        const int steps = sphere ? slices / 2 : 12;
        const auto start = static_cast<unsigned>(mesh.vertices.size());
        for (int j = 0; j <= steps; ++j) {
            const auto angle = sphere ? glm::pi<float>() * (float(j) / steps - .5f) : glm::two_pi<float>() * j / steps;
            for (int i = 0; i < slices; ++i) {
                const float t = glm::two_pi<float>() * i / slices;
                const vec3 radial(std::cos(t), 0.f, -std::sin(t));
                const auto normal = std::cos(angle) * radial + vec3(0, std::sin(angle), 0);
                vertex(center + rotation * (orbit * radial + radius * normal), rotation * normal);
                if (!j) continue;
                const unsigned a = start + (j - 1) * slices + i;
                const unsigned b = start + (j - 1) * slices + (i + 1) % slices;
                if (!sphere || j != 1) mesh.indices.insert(mesh.indices.end(), {a, b, b + slices});
                if (!sphere || j != steps) mesh.indices.insert(mesh.indices.end(), {a, b + slices, a + slices});
            }
        }
    }

    // 沿外壁从下向上依次连接半径和高度，保留肩部硬边和斜面倒角。
    void lathe(vec3 center, std::initializer_list<glm::vec2> profile, mat3 rotation = mat3(1)) {
        constexpr unsigned count = 128;
        auto a = *profile.begin();
        for (auto it = profile.begin() + 1; it != profile.end(); ++it) {
            const auto b = *it;
            const auto first = static_cast<unsigned>(mesh.vertices.size());
            for (unsigned i = 0; i < count; ++i) {
                const float t = glm::two_pi<float>() * i / count;
                const vec3 radial(std::cos(t), 0.f, -std::sin(t));
                const auto n = rotation * glm::normalize((b.y - a.y) * radial + vec3(0, a.x - b.x, 0));
                for (auto p : {a, b}) vertex(center + rotation * (p.x * radial + vec3(0, p.y, 0)), n);
                const auto left = first + 2 * i, right = first + 2 * ((i + 1) % count);
                if (a.x > 0) mesh.indices.insert(mesh.indices.end(), {left, right, right + 1});
                if (b.x > 0) mesh.indices.insert(mesh.indices.end(), {left, right + 1, left + 1});
            }
            a = b;
        }
    }
private:
    unsigned vertex(vec3 position, vec3 normal) {
        MeshVertex v{};
        v.position = position;
        v.normal = normal;
        mesh.vertices.push_back(v);
        mesh.localBounds.encapsulate(position);
        return static_cast<unsigned>(mesh.vertices.size() - 1);
    }
};

void light(Scene& scene, const char* name, vec3 position, vec3 target, vec3 color, float power,
    float inner, float outer, bool shadows) {
    auto node = std::make_unique<SceneNode>(name);
    node->getTransform().setLocalPosition(position);
    SceneLight l;
    l.type = LightType::Spot;
    l.direction = glm::normalize(target - position);
    l.color = color;
    l.intensity = power;
    l.innerAngle = inner;
    l.outerAngle = outer;
    l.range = 13.f;
    l.castShadows = shadows;
    node->setLight(l);
    if (!scene.attach(std::move(node))) throw std::runtime_error("Cannot attach gallery light");
}

} // 匿名命名空间结束

SceneNode* addViewerOrrery(Scene& scene, AssetManager& assets) {
    const vec3 origin(0), pivot(0, 1.74f, 0);
    const vec3 brass(.82f, .48f, .15f), bronze(.34f, .158f, .052f);
    const mat3 tilt = turn(18, {0, 0, 1}) * turn(9, {1, 0, 0});
    const mat3 meridian = turn(22) * turn(90, {1, 0, 0});
    const mat3 ecliptic = turn(-28, {0, 0, 1}) * turn(15, {1, 0, 0});
    Part core("青金星核", {.003f,.063f,.229f}, .5f, .235f);
    core.round(origin, 0, .55f);
    auto* focus = core.publish(scene, assets, "orrery:core", pivot);
    Part inlay("星图金丝", brass, .87f, .24f);
    for (int i = -2; i <= 2; ++i) {
        const float y = .18f * i;
        inlay.round(tilt * vec3(0,y,0), std::sqrt(.55f*.55f-y*y), i ? .0038f : .009f, tilt);
    }
    for (int i = 0; i < 6; ++i) inlay.round(origin, .55f, .0035f, tilt * turn(i*30.f) * turn(90, {1,0,0}));
    inlay.publish(scene, assets, "orrery:inlay", pivot, false);

    Part rings("黄铜子午环", brass, .94f, .215f);
    rings.lathe(origin, {{1.194f,-.056f},{1.247f,-.056f},{1.26f,-.043f},{1.26f,.043f},
        {1.247f,.056f},{1.194f,.056f},{1.18f,.042f},{1.18f,-.042f},{1.194f,-.056f}}, meridian);
    rings.round(origin, 1.145f, .012f, meridian);
    rings.round(origin, .82f, .023f, tilt * turn(-37) * turn(90,{1,0,0}));
    rings.round(origin, 1.075f, .016f, turn(29,{0,0,1}) * turn(-16,{1,0,0}));
    rings.round(meridian * vec3(0,-.056f,0), 1.195f, .008f, meridian);
    rings.round(meridian * vec3(0,-.056f,0), 1.244f, .008f, meridian);
    rings.publish(scene, assets, "orrery:meridian", pivot);
    Part enamel("子午环珐琅", {.008f,.046f,.06f}, .6f, .29f);
    for (int i = 0; i < 120; ++i) {
        const auto t = meridian * turn(3.f*i);
        enamel.box(t*vec3(1.22f,-.058f,0), {i%5==0?.04f:.023f,.005f,i%5==0?.019f:.008f}, t);
    }
    enamel.publish(scene, assets, "orrery:enamel", pivot, false);

    Part orbit("黄道刻盘", bronze, .86f, .26f);
    orbit.lathe(origin, {{1.208f,-.054f},{1.244f,-.054f},{1.252f,-.046f},{1.252f,.046f},
        {1.244f,.054f},{1.208f,.054f},{1.208f,-.054f}}, ecliptic);
    orbit.publish(scene, assets, "orrery:ecliptic", pivot);
    Part ticks("黄道分度", brass, .82f, .2f);
    for (float y : {-.054f,.054f}) ticks.round(ecliptic * vec3(0,y,0), 1.24f, .014f, ecliptic);
    for (int i = 0; i < 144; ++i) {
        const auto t = ecliptic * turn(i*2.5f);
        const auto h = i%12==0 ? .086f : i%3==0 ? .055f : .029f;
        ticks.box(t * vec3(1.254f, h*.5f-.044f, 0), {.006f,h,i%12==0?.022f:.009f}, t);
    }
    ticks.publish(scene, assets, "orrery:ticks", pivot, false);
    Part axis("极轴与配重", brass, .78f, .23f);
    axis.lathe(origin, {{0,-1.30f},{.035f,-1.30f},{.035f,1.31f},{0,1.31f}}, tilt);
    for (float sign : {-1.f,1.f}) {
        axis.round(tilt*vec3(0,sign*1.27f,0), 0, .075f, mat3(1), 36);
        axis.round(tilt*vec3(0,sign*.57f,0), 0, .084f, mat3(1), 36);
    }
    axis.round(ecliptic * turn(10) * vec3(1.24f,0,0), 0, .143f, mat3(1), 48);
    axis.lathe(origin, {{.048f,1.30f},{.048f,1.368f},{.074f,1.38f},{.074f,1.398f},
        {.036f,1.42f},{0,1.553f}}, tilt);
    axis.publish(scene, assets, "orrery:axis", pivot);
    Part stars("繁星镶嵌", {.86f,.62f,.2f}, .55f, .25f, {.97f,.56f,.105f});
    for (int i = 1; i <= 112; ++i) {
        // 黄金角均匀分布于球面，星点随青金球的姿态一同倾斜。
        const float y = (i-.5f)/56.f - 1.f;
        const auto direction = turn(i*137.508f) * vec3(std::sqrt(1.f-y*y),y,0);
        stars.round(tilt*direction*.55f, 0, i%9==0?.016f:.0075f, mat3(1), 10);
    }
    stars.publish(scene, assets, "orrery:stars", pivot, false);
    Part moon("琉璃伴星", {.15f,.68f,.84f}, 0.f, .12f);
    auto& glass = moon.mesh.material->material;
    glass.transmission = .8f;
    glass.opacity = .84f;
    glass.refractiveIndex = 1.46f;
    glass.transmissionThickness = .23f;
    glass.transmissionAbsorption = {1.f,.14f,.03f};
    moon.round(origin, 0, .172f, mat3(1), 56);
    moon.publish(scene, assets, "orrery:moon", pivot + ecliptic * turn(212) * vec3(1.24f,0,0), false);

    Part base("黑曜石底座", {.025f,.043f,.054f}, .29f, .28f);
    base.lathe(origin, {{1.05f,0},{1.12f,.045f},{1.12f,.125f},{1.085f,.16f},{1.01f,.16f},
        {.945f,.22f},{.945f,.277f},{.902f,.312f},{0,.312f}});
    base.publish(scene, assets, "orrery:base", origin);
    Part trim("环形台阶与支承", brass, .88f, .25f);
    trim.round({0,.137f,0},1.11f,.016f);
    trim.round({0,.272f,0},.947f,.013f);
    trim.round({0,.312f,0},.815f,.007f);
    trim.lathe(origin, {{.39f,.312f},{.39f,.35f},{.34f,.375f},{.24f,.384f},
        {.15f,.434f},{.15f,.51f},{0,.51f}});
    for (int i=0; i<60; ++i) {
        const auto t = turn(6.f*i);
        trim.box(t * vec3(.87f,.314f,0), {i%5==0?.068f:.028f,.005f,.012f}, t);
    }
    trim.publish(scene, assets, "orrery:trim", origin);

    Part wall("深蓝展墙", {.004f,.014f,.039f}, .27f, .77f);
    wall.box({0,3,-4.5f},{18,8,.16f});
    for (float side : {-1.f,1.f}) wall.box({side*5.f,3,0},{.2f,8,12});
    wall.publish(scene, assets, "orrery:walls", origin, false);
    Part floor("板岩地坪", {.017f,.035f,.056f}, .34f, .45f);
    floor.box({0,-.11f,0},{14,.22f,14});
    floor.publish(scene, assets, "orrery:floor", origin, false);
    Part seams("地坪铜嵌线", bronze, .7f, .32f);
    for (int i=-4; i<=4; ++i) {
        seams.box({(i+.5f)*1.6f,0,0},{.008f,.002f,12});
        seams.box({0,0,(i+.5f)*1.6f},{12,.002f,.008f});
    }
    for (auto radius : {1.42f,1.455f,2.38f}) seams.round(origin,radius,.006f);
    seams.publish(scene, assets, "orrery:floor-inlay", origin, false);
    Part panels("展厅壁柱", {.016f,.034f,.065f}, .36f, .52f);
    Part dawn("西窗余晖", {.05f,.056f,.069f}, .1f, .62f, {.48f,.261f,.106f});
    Part window("高窗天光", {.015f,.046f,.12f}, .2f, .52f, {.021f,.058f,.12f});
    Part ribs("拱廊石柱", {.012f,.024f,.04f}, .11f, .62f);
    Part mullions("格栅与窗框", bronze, .68f, .33f);
    for (float sign : {-1.f,1.f}) {
        for (float x : {2.42f,4.13f}) {
            panels.box({sign*x,3,-4.07f},{.43f,6,.6f});
            panels.box({sign*x,.34f,-4.02f},{.62f,.68f,.8f});
            mullions.box({sign*x,.71f,-4.02f},{.65f,.06f,.83f});
            for (float offset : {-.13f,.13f}) mullions.box({sign*x+offset,3,-3.76f},{.027f,6,.03f});
        }
        const float x = sign * 3.27f;
        (sign < 0 ? dawn : window).box({x,3.35f,-4.21f},{1.32f,4.7f,.1f});
        for (float z : {-3.4f, -.3f, 2.3f}) {
            const vec3 foot(sign*4.37f, 0, z);
            ribs.lathe(foot, {{.46f,0},{.46f,.21f},{.38f,.32f},{.38f,.9f},{.32f,1.07f},{.29f,6.f}});
            for (float y : {.3f,.9f,1.f}) mullions.round(foot+vec3(0,y,0), y==1.f?.35f:.39f,.024f);
        }
        for (int i = 0; i < 6; ++i) {
            const float dx = sign * (1.63f + i*.092f);
            ribs.box({dx,2.8f,-4.29f},{.052f,5.6f,.33f});
        }
        for (int i = 0; i < 3; ++i) {
            const vec3 edge(sign*4.35f,.09f+i*.17f,-2.f);
            panels.box(edge,{3.5f-i*.44f,.18f,10});
            mullions.box(edge+vec3(0,.09f,0),{3.51f-i*.44f,.02f,10});
        }
        for (int i=-2;i<=2;++i) mullions.box({x+i*.245f,3.35f,-4.08f},{.04f,4.7f,.15f});
        for (int i=0;i<=5;++i) mullions.box({x,1.f+i*.79f,-4.08f},{1.4f,.06f,.15f});
        panels.box({x,.54f,-4.09f},{1.4f,1.08f,.42f});
    }
    panels.box({0,.36f,-4.22f},{10,.72f,.3f});
    mullions.box({0,.73f,-4.21f},{10,.036f,.34f});
    panels.publish(scene, assets, "orrery:columns", origin);
    window.publish(scene, assets, "orrery:windows", origin, false);
    dawn.publish(scene, assets, "orrery:dawn", origin, false);
    ribs.publish(scene, assets, "orrery:ribs", origin);
    mullions.publish(scene, assets, "orrery:mullions", origin, false);

    light(scene,"展台主光",{-2.3f,5.8f,2.1f},{0,1.f,0},{1,.75f,.48f},15.f,10.f,18.f,true);
    light(scene,"斜窗暖光",{-3.25f,3.97f,-3.91f},{1.85f,-.22f,.47f},{1,.608f,.22f},188.f,3.3f,7.5f,true);
    light(scene,"冷调轮廓",{2.5f,3.5f,-2.f},pivot,{.21f,.54f,1.f},15.f,11.f,24.f,true);
    light(scene,"穹壁洗光",{-.4f,.2f,-3.72f},{0,2.9f,-4.41f},{.04f,.29f,1.f},5.f,12.f,38.f,true);
    auto fog = std::make_unique<SceneNode>("室内微尘");
    fog->getTransform().setLocalPosition({0,2.4f,-.5f});
    fog->getTransform().setLocalScale({5,3,3.4f});
    fog->setFogMedium(FogMedium{FogMediumShape::Box,.016f,{.84f,.89f,.96f},.18f,6.f,
        FogDensityProfile{.16f,vec3(0),0}});
    if (!scene.attach(std::move(fog))) throw std::runtime_error("Cannot attach gallery haze");
    scene.setEnvironmentHdrPath("resources/textures/hdr/newport_loft.hdr");
    return focus;
}

} // 命名空间 realtimerenderingengine 结束
