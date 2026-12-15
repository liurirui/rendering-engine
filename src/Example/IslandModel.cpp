#include "IslandModel.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Scene/Scene.h>
#include <glm/gtc/constants.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace realtimerenderingengine {
using glm::vec3;

int IslandModel::paint(const char* name, vec3 color, float glow) {
    auto value = std::make_shared<MaterialAsset>();
    value->name = name;
    auto& surface = value->material;
    surface.workflow = MaterialWorkflow::MetallicRoughness;
    surface.diffuseColor = color;
    surface.emissiveColor = color * glow;
    surface.ambientColor = {.38f, .44f, .54f};
    surface.roughness = .82f;
    layers_.push_back({std::move(value)});
    return static_cast<int>(layers_.size()) - 1;
}

void IslandModel::tri(int paint, vec3 a, vec3 b, vec3 c) {
    const auto normal = glm::cross(b - a, c - a);
    if (glm::dot(normal, normal) < 1.e-15f) return;
    auto& part = layers_.at(paint);
    auto& indices = detailError_ > 0 ? part.detail : part.base;
    part.error = (std::max)(part.error, detailError_);
    const auto n = glm::normalize(normal);
    for (const auto& position : {a, b, c}) {
        indices.push_back(static_cast<unsigned>(mesh_.vertices.size()));
        auto& vertex = mesh_.vertices.emplace_back();
        vertex.position = position;
        vertex.normal = n;
    }
}

void IslandModel::quad(int paint, vec3 a, vec3 b, vec3 c, vec3 d) {
    tri(paint, a, b, c);
    tri(paint, c, d, a);
}

void IslandModel::box(int paint, vec3 center, vec3 size, glm::mat3 rot) {
    const auto axes = glm::mat3(rot[0]*size.x, rot[1]*size.y, rot[2]*size.z) * .5f;
    for (int i = 0; i < 3; ++i) {
        const vec3 u = axes[(i+1)%3], v = axes[(i+2)%3];
        const vec3 p = center + axes[i], q = center - axes[i];
        quad(paint, p-u-v, p+u-v, p+u+v, p-u+v);
        quad(paint, q-u-v, q-u+v, q+u+v, q+u-v);
    }
}

void IslandModel::tower(int paint, vec3 base, float r0, float r1, float height, int sides) {
    const vec3 top = base + vec3(0,height,0);
    const auto ray = [=](int i) {
        const float angle = glm::two_pi<float>() * (i % sides) / sides;
        return vec3(std::sin(angle), 0, std::cos(angle));
    };
    for (int i=0; i<sides; ++i) {
        const auto a = ray(i), b = ray(i+1);
        quad(paint, base+a*r0, base+b*r0, top+b*r1, top+a*r1);
        if (r0 > 0) tri(paint, base, base+b*r0, base+a*r0);
        if (r1 > 0) tri(paint, top, top+a*r1, top+b*r1);
    }
}

void IslandModel::beam(int paint, vec3 a, vec3 b, float width, float depth) {
    if (glm::length(b-a) < .00001f) return;
    const vec3 y = glm::normalize(b-a);
    const vec3 x = glm::normalize(glm::cross(y, std::abs(y.z) > .999f ? vec3(1,0,0) : vec3(0,0,1)));
    box(paint, (a+b)*.5f, {width,glm::length(b-a),depth}, {x,y,glm::cross(x,y)});
}

void IslandModel::upload(AssetManager& assets, const std::string& key) {
    mesh_.name = key;
    mesh_.hasNormals = true;
    for (const auto& layer : layers_) {
        if (layer.base.empty() && layer.detail.empty()) continue;
        const std::string slot = layer.material->name;
        if (!mesh_.materials.emplace(slot,layer.material).second)
            throw std::invalid_argument("Duplicate island material slot: " + slot);
        const auto begin = static_cast<unsigned>(mesh_.indices.size());
        for (const auto* group : {&layer.base, &layer.detail})
            mesh_.indices.insert(mesh_.indices.end(), group->begin(), group->end());
        MeshPrimitive part{slot,slot};
        part.levels.push_back({{begin, static_cast<unsigned>(mesh_.indices.size())-begin}});
        if (!layer.detail.empty() && !layer.base.empty()) {
            MeshLevel far;
            far.range = {begin,static_cast<unsigned>(layer.base.size())};
            far.geometricError = layer.error;
            part.levels.push_back(far);
        }
        mesh_.primitives.push_back(std::move(part));
    }
    asset_ = assets.loadProceduralMesh("viewer:windtide/" + key, mesh_);
    if (!asset_) throw std::runtime_error("Failed to upload island mesh " + key);
    mesh_ = {};
    layers_.clear();
}

SceneNode* IslandModel::place(Scene& scene, const std::string& name, vec3 position,
    float yaw, float scale, bool casts, SceneNode* parent) const {
    auto node = std::make_unique<SceneNode>(name);
    node->getTransform().setLocalPosition(position);
    node->getTransform().setLocalRotation({0,yaw,0});
    node->getTransform().setLocalScale(vec3(scale));
    for (const auto& part : asset_->primitives) {
        auto slot = std::make_unique<Mesh>();
        slot->name = part.id;
        slot->primitiveId = part.id;
        slot->materialSlot = part.materialSlot;
        slot->castShadows = casts;
        slot->materialAsset = asset_->materials.at(part.materialSlot);
        slot->source = asset_;
        slot->publishGeometry(asset_);
        if (!slot->matchesGeometryRange()) throw std::runtime_error("Invalid island material range");
        node->addMesh(std::move(slot));
    }
    auto* result = node.get();
    if (!scene.attach(std::move(node), parent)) throw std::runtime_error("Cannot add island node");
    return result;
}
} // 命名空间 realtimerenderingengine
