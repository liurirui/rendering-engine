#include "OutdoorFoliage.h"

#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Scene/Scene.h>
#include <algorithm>
#include <cmath>
#include <glm/gtc/constants.hpp>
#include <initializer_list>
#include <string>
#include <utility>

namespace realtimerenderingengine {
namespace {

using glm::vec3;

// 水平截面从根向顶排列。偏心截面让树冠、枝干和草叶有不同的倾向。
struct Ring {
    vec3 center;
    float radius;
};

void face(MeshAsset& mesh, vec3 a, vec3 b, vec3 c) {
    const vec3 normal = glm::normalize(glm::cross(b - a, c - a));
    for (const auto& p : {a, b, c}) {
        MeshVertex v{};
        v.position = p;
        v.normal = normal;
        mesh.indices.push_back(static_cast<unsigned>(mesh.vertices.size()));
        mesh.vertices.push_back(v);
    }
}

class PlantBuilder {
public:
    explicit PlantBuilder(std::string name) {
        mesh.name = std::move(name);
        mesh.hasNormals = true;
        mesh.indexType = IndexType::UInt16;
    }

    template<class Build>
    void layer(const std::string& slot, vec3 linearColor, int coarseSides, Build build) {
        auto material = std::make_shared<MaterialAsset>();
        material->name = mesh.name + " / " + slot;
        material->material.workflow = MaterialWorkflow::MetallicRoughness;
        material->material.diffuseColor = linearColor;
        material->material.roughness = .91f;
        mesh.materials.emplace(slot, material);

        MeshPrimitive part{slot, slot};
        maxRadius = 0.f;
        for (int sides : {2 * coarseSides, coarseSides}) {
            const auto first = static_cast<std::uint32_t>(mesh.indices.size());
            build(sides);
            MeshLevel level;
            level.range = {first, static_cast<std::uint32_t>(mesh.indices.size()) - first};
            // 远级保留隔点截面顶点，环间为线性插值。最大偏差不超过最宽环的弦高。
            if (sides == coarseSides)
                level.geometricError = maxRadius * (1.f - std::cos(glm::pi<float>() / sides));
            part.levels.push_back(level);
        }
        mesh.primitives.push_back(std::move(part));
    }

    void shape(int sides, float phase, std::initializer_list<Ring> rings) {
        const auto direction = [=](int i) {
            const float angle = phase + glm::two_pi<float>() * (i % sides) / sides;
            return vec3(std::cos(angle), 0, std::sin(angle));
        };
        Ring lo = *rings.begin();
        for (auto ring = rings.begin() + 1; ring != rings.end(); ++ring) {
            const auto& hi = *ring;
            maxRadius = (std::max)({maxRadius, lo.radius, hi.radius});
            for (int i = 0; i < sides; ++i) {
                const auto u = direction(i), v = direction(i + 1);
                const vec3 a = lo.center + lo.radius * u, b = hi.center + hi.radius * u;
                // 尖顶或底面中心只有一个顶点，跳过相应的零面积半片。
                if (hi.radius > 0) face(mesh, a, b, hi.center + hi.radius * v);
                if (lo.radius > 0) face(mesh, a, hi.center + hi.radius * v, lo.center + lo.radius * v);
            }
            lo = hi;
        }
    }

    void crown(int sides, vec3 center, float radius, float height, float phase) {
        shape(sides, phase, {
            {center - vec3(0, height, 0), 0},
            {center - vec3(0, .48f * height, 0), .81f * radius},
            {center + vec3(0, .12f * height, 0), radius},
            {center + vec3(.05f, .73f * height, 0), .68f * radius},
            {center + vec3(.09f, height, .04f), 0}});
    }

    MeshAsset mesh;
private:
    float maxRadius = 0.f;
};

void broadleaf(PlantBuilder& b) {
    b.layer("Bark", {.23f, .104f, .046f}, 4, [&](int n) {
        b.shape(n, .2f, {{{0, 0, 0}, 0}, {{0, 0, 0}, .22f}, {{-.04f, 1.2f, 0}, .13f}, {{.08f, 3.3f, 0}, 0}});
        for (float side : {-1.f, 1.f})
            b.shape(n, .4f, {{{-.03f, 1.3f, 0}, .092f}, {{side * .8f, 2.65f, .08f}, 0}});
    });
    b.layer("Lower leaves", {.112f, .278f, .063f}, 5, [&](int n) {
        b.crown(n, {-.75f, 2.64f, .08f}, .95f, .85f, .22f);
        b.crown(n, {.68f, 2.82f, .29f}, 1.02f, .97f, .43f);
        b.crown(n, {.09f, 2.88f, -.72f}, 1.01f, .88f, .18f);
    });
    b.layer("Sunlit leaves", {.323f, .53f, .088f}, 6, [&](int n) {
        b.crown(n, {-.29f, 3.58f, -.13f}, 1.17f, 1.02f, .13f);
        b.crown(n, {.38f, 3.38f, .71f}, .82f, .72f, .51f);
    });
}

void pine(PlantBuilder& b) {
    b.layer("Bark", {.155f, .079f, .045f}, 4, [&](int n) {
        b.shape(n, 0, {{{0, 0, 0}, 0}, {{0, 0, 0}, .17f}, {{0, 3.8f, 0}, 0}});
    });
    const auto skirt = [&](int n, float y, float radius, float peak, float phase) {
        b.shape(n, phase, {{{0, y - .15f, 0}, 0}, {{0, y, 0}, radius},
            {{0, y + .51f, 0}, .68f * radius}, {{.06f, peak, 0}, 0}});
    };
    b.layer("Deep needles", {.019f, .115f, .105f}, 6, [&](int n) {
        skirt(n, .94f, 1.25f, 3.39f, .22f);
        skirt(n, 1.82f, 1.08f, 4.17f, .48f);
    });
    b.layer("New needles", {.045f, .217f, .166f}, 5, [&](int n) {
        skirt(n, 2.72f, .89f, 4.94f, .05f);
        skirt(n, 3.61f, .63f, 5.6f, .33f);
    });
}

void grass(PlantBuilder& b) {
    const auto blade = [&](int n, vec3 root, vec3 lean, float r) {
        b.shape(n, .2f, {{root, 0.f}, {root + vec3(0, .04f, 0), r}, {root + lean, 0.f}});
    };
    b.layer("Meadow", {.169f, .346f, .065f}, 3, [&](int n) {
        blade(n, {-.17f, 0, -.05f}, {-.22f, .29f, .04f}, .081f);
        blade(n, {.16f, 0, .04f}, {.19f, .33f, -.08f}, .082f);
        blade(n, {.02f, 0, -.11f}, {.04f, .39f, -.17f}, .095f);
    });
    b.layer("Tips", {.379f, .544f, .109f}, 3, [&](int n) {
        blade(n, {-.05f, 0, .02f}, {-.04f, .45f, .05f}, .093f);
        blade(n, {.08f, 0, .13f}, {.06f, .25f, .17f}, .078f);
    });
}

} // 匿名命名空间结束

SceneNode* OutdoorFoliage::add(Scene& scene, AssetManager& assets, OutdoorPlant plant, const glm::vec3& position,
    float scale, float yawRadians) {
    const auto index = static_cast<std::size_t>(plant);
    if (index >= meshes_.size() || !std::isfinite(scale) || scale <= 0.f || !std::isfinite(yawRadians) ||
        glm::any(glm::isnan(position)) || glm::any(glm::isinf(position))) return nullptr;
    auto geometry = meshes_[index].lock();
    if (!geometry) {
        constexpr const char* names[] = {"Broadleaf", "Pine", "Grass"};
        PlantBuilder builder(names[index]);
        switch (plant) {
        case OutdoorPlant::Deciduous: broadleaf(builder); break;
        case OutdoorPlant::Pine: pine(builder); break;
        case OutdoorPlant::Grass: grass(builder); break;
        }
        geometry = assets.loadProceduralMesh("viewer:outdoor/" + builder.mesh.name, builder.mesh);
        if (!geometry) return nullptr;
        meshes_[index] = geometry;
    }

    auto node = std::make_unique<SceneNode>(geometry->name);
    node->getTransform().setLocalPosition(position);
    node->getTransform().setLocalScale(vec3(scale));
    node->getTransform().setLocalRotation({0, glm::degrees(yawRadians), 0});
    for (const auto& part : geometry->primitives) {
        auto mesh = std::make_unique<Mesh>();
        mesh->name = geometry->name + " / " + part.id;
        mesh->source = geometry;
        mesh->primitiveId = part.id;
        mesh->materialSlot = part.materialSlot;
        mesh->materialAsset = geometry->materials.at(part.materialSlot);
        mesh->publishGeometry(geometry);
        if (!mesh->matchesGeometryRange()) return nullptr;
        // 同根各段使用相同剪切幅度，避免树冠与树干在风中分离。
        mesh->windBend = plant == OutdoorPlant::Grass ? .13f : .022f;
        node->addMesh(std::move(mesh));
    }
    auto* result = node.get();
    return scene.attach(std::move(node)) ? result : nullptr;
}

} // 命名空间 realtimerenderingengine
