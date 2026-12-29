#include "mesh_basis_fixture.h"
#include <Assets/AssetTypes.h>
#include <Scene/Scene.h>
#include <Base/Camera.h>
#include <Renderer/MeshLod.h>
#include <glm/ext/matrix_clip_space.hpp>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <tuple>

using namespace realtimerenderingengine;

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void verifyProjectedLod() {
    MeshPrimitive part;
    part.levels.resize(3);
    for (auto& level : part.levels) {
        level.bounds.encapsulate({-1.f, -1.f, 0.f});
        level.bounds.encapsulate({1.f, 1.f, 0.f});
    }
    part.levels[1].geometricError = .1f;
    part.levels[2].geometricError = .4f;
    CameraView camera;
    // 1000 像素高、投影系数 1，对应焦距 500 像素。一级误差在 25 米处正好为两像素。
    const auto at = [&](float distance, int last, float scale = 1.f, int height = 1000) {
        glm::mat4 world(1.f);
        world[3].z = -distance;
        world[0].x = scale;
        return projectedMeshLevel(part, world, camera, height, 2.f,
            last < 0 ? std::nullopt : std::optional<std::size_t>(last));
    };
    require(at(24, -1) == 0 && at(26, -1) == 1 && at(110, -1) == 2, "incorrect projected size");
    require(at(24, 1) == 1 && at(26, 0) == 0 && at(28, 0) == 1 && at(22, 1) == 0,
        "LOD hysteresis lost its entry or exit threshold");
    require(at(40, -1, -2) == 0 && at(40, -1, 1, 2000) == 0 && at(.05f, 2) == 0,
        "LOD ignored scale, resolution or near plane");
    // 绑定姿态处在 40 米以外。关节移到 20 米处或放大两倍都必须恢复原级。
    MeshPose pose;
    pose.joints.emplace_back(1.f);
    glm::mat4 world(1.f);
    world[3].z = -40.f;
    const auto animated = [&] { return projectedMeshLevel(part, world, camera, 1000, 2.f, {}, &pose); };
    require(animated() == 1, "identity skin lost the static LOD");
    pose.joints[0][3].z = 20.f;
    require(animated() == 0, "near animated joint did not restore detail");
    pose.joints[0][3].z = 0.f;
    pose.joints[0][0].x = 2.f;
    require(animated() == 0, "animated scale was not included in LOD");
    part.levels[1].geometricError = 0.f;
    require(at(900, 2) == 0, "legacy manual levels were selected automatically");
}

void triangle(MeshAsset& asset, const glm::vec3& center) {
    for (const auto corner : {glm::vec3(-1, -1, 0), glm::vec3(1, -1, 0), glm::vec3(0, 1, 0)}) {
        asset.indices.push_back(static_cast<unsigned>(asset.vertices.size()));
        asset.vertices.emplace_back().position = center + corner;
    }
}

Mesh& addSlot(SceneNode& node, const std::shared_ptr<MeshAsset>& asset) {
    auto mesh = std::make_unique<Mesh>();
    mesh->source = asset;
    mesh->localBounds = asset->localBounds;
    node.addMesh(std::move(mesh));
    return *node.getMeshes().back();
}

// 独立参考只在世界空间求直线与平面的交点，再用三个子三角形的有向面积求重心。
// 不读包围盒、BVH 或局部射线，也不依赖遍历顺序解决同距命中。
std::optional<MeshHit> bruteForce(Scene& scene, const glm::dvec3& origin, const glm::dvec3& direction) {
    std::optional<MeshHit> best;
    scene.updateWorldTransforms();
    for (const auto* node : scene.getMeshNodes()) {
        if (!scene.isVisibleInHierarchy(node)) continue;
        const glm::dmat4 world(node->getTransform().worldMatrix());
        if (glm::determinant(glm::dmat3(world)) == 0) continue;
        for (const auto& mesh : node->getMeshes()) {
            if (!mesh->visible || !mesh->source) continue;
            const auto& asset = *mesh->source;
            const std::size_t first = mesh->range ? mesh->range->firstIndex : 0;
            const std::size_t count = mesh->range ? mesh->range->indexCount : asset.indices.size();
            if (first % 3 || count % 3 || first > asset.indices.size() || count > asset.indices.size() - first) continue;
            const auto point = [&](std::size_t index) {
                const auto& vertex = asset.vertices.at(asset.indices.at(index));
                return glm::dvec3(world * glm::dvec4(vertex.position, 1.0));
            };
            for (std::size_t i = first; i < first + count; i += 3) {
                const auto a = point(i), b = point(i + 1), c = point(i + 2);
                const auto normal = glm::cross(b - a, c - a);
                const double denominator = glm::dot(normal, direction);
                if (denominator == 0) continue;
                const double t = glm::dot(normal, a - origin) / denominator;
                if (t < 0) continue;
                const auto p = origin + direction * t;
                const auto fraction = [&](const glm::dvec3& x, const glm::dvec3& y) {
                    return glm::dot(glm::cross(x - p, y - p), normal) / glm::dot(normal, normal);
                };
                const glm::dvec3 weights(fraction(b, c), fraction(c, a), fraction(a, b));
                if (weights.x < 0 || weights.y < 0 || weights.z < 0) continue;
                MeshHit hit{};
                hit.node = node->getId();
                hit.slot = mesh->slotId();
                hit.face = static_cast<std::uint32_t>(i / 3);
                hit.position = p;
                hit.distance = glm::distance(origin, p);
                hit.barycentric = weights;
                if (!best || std::tie(hit.distance, hit.node, hit.slot, hit.face) <
                    std::tie(best->distance, best->node, best->slot, best->face)) best = hit;
            }
        }
    }
    return best;
}

std::optional<MeshHit> compare(Scene& scene, glm::dvec3 origin, glm::dvec3 direction) {
    const auto actual = scene.pickRay(origin, direction);
    const auto expected = bruteForce(scene, origin, direction);
    require(bool(actual) == bool(expected), "BVH and world reference disagree on hit presence");
    if (!expected) return {};
    require(actual->node == expected->node && actual->slot == expected->slot && actual->face == expected->face,
        "BVH picked the wrong node, slot or face");
    const double tolerance = 1.e-8 * (std::max)(1.0, expected->distance);
    require(std::abs(actual->distance - expected->distance) <= tolerance &&
        glm::distance(actual->position, expected->position) <= tolerance &&
        glm::distance(actual->barycentric, expected->barycentric) < 1.e-8, "incorrect world hit or vertex weights");
    return actual;
}

void verifyHoleAndRebuild() {
    Scene scene("hole");
    auto frame = std::make_shared<MeshAsset>();
    // 左右两片跨过后方三角形的深度，包围盒相交。穿过中央空洞的射线只碰到前景的退化面。
    triangle(*frame, {-2, 0, 2});
    triangle(*frame, {2, 0, -2});
    triangle(*frame, {0, 0, 3});
    for (unsigned i = 6; i < 9; ++i) frame->vertices[i].position.y = 0;
    auto back = std::make_shared<MeshAsset>();
    triangle(*back, {0, 0, 0});
    require(frame->rebuildGeometry() && back->rebuildGeometry(), "could not build hole fixture");
    auto front = std::make_unique<SceneNode>();
    auto rear = std::make_unique<SceneNode>();
    auto& mesh = addSlot(*front, frame);
    addSlot(*rear, back);
    const auto rearId = rear->getId();
    require(scene.attach(std::move(front)) && scene.attach(std::move(rear)), "could not attach hole fixture");
    const auto center = [&] { return compare(scene, {0, 0, 5}, {0, 0, -8}); };
    require(center().value().node == rearId, "empty space blocked the rear triangle");
    require(!compare(scene, {0, 0, 5}, {0, 0, 2}), "intersection behind origin");
    auto edited = std::make_shared<MeshAsset>(*frame);
    for (unsigned i = 0; i < 3; ++i) edited->vertices[i].position.x += 2;
    // 第二片移到旧包围盒之外，能区分更新顶点和同步重建空间索引。
    for (unsigned i = 3; i < 6; ++i) edited->vertices[i].position.x += 4;
    require(edited->rebuildGeometry(), "edited geometry rebuild failed");
    mesh.source = edited;
    mesh.localBounds = edited->localBounds;
    require(center().value().node != rearId && compare(scene, {6, 0, 5}, {0, 0, -1}).value().face == 1 &&
        !compare(scene, {-2, 0, 5}, {0, 0, -1}), "moved face not picked after rebuild");
    mesh.visible = false;
    require(center().value().node == rearId, "hidden slot blocked the rear triangle");
}

void verifyWorldDistance() {
    Scene scene("world distance");
    auto asset = std::make_shared<MeshAsset>();
    triangle(*asset, {0, 0, 0});
    require(asset->rebuildGeometry(), "could not build scaled geometry");
    const auto add = [&](float z, float scale) {
        auto node = std::make_unique<SceneNode>();
        auto* result = node.get();
        node->getTransform().setLocalPosition({0, 0, z});
        node->getTransform().setLocalScale({1, 1, scale});
        addSlot(*node, asset);
        require(scene.attach(std::move(node)), "could not attach scaled geometry");
        return result;
    };
    // 沿 Z 压成零厚度仍保留三角形，但变换已不可逆。最远对象的局部射线方向极小。
    add(3, 0);
    auto* nearNode = add(2, .05f);
    auto* farNode = add(0, 1.e20f);
    const auto cast = [&] { return compare(scene, {.15, .1, 4}, {0, 0, -7}); };
    require(cast().value().node == nearNode->getId(), "compared local distances");
    for (double scale : {1.e-200, 1.e200}) {
        const auto hit = scene.pickRay({.15, .1, 4}, {0, 0, -scale});
        require(hit && hit->node == nearNode->getId() && hit->distance == 2, "ray magnitude affected picking");
    }
    nearNode->setPickable(false);
    const auto through = scene.pickRay({.15, .1, 4}, {0, 0, -1});
    const auto copy = scene.copySubtree(*nearNode);
    require(through && through->node == farNode->getId() && scene.isVisibleInHierarchy(nearNode) &&
        copy && !copy->isPickable(), "non-pickable geometry blocked a ray, disappeared or lost its flag on copy");
    nearNode->setPickable(true);
    nearNode->setVisible(false);
    require(cast().value().node == farNode->getId(), "huge scale lost a valid ray");
    require(!scene.pickRay({0, 0, 4}, {0, 0, 0}) &&
        !scene.pickRay({0, 0, 4}, {0, 0, std::numeric_limits<double>::quiet_NaN()}), "accepted invalid ray");
    require(scene.reparent(farNode, nearNode) && !cast(), "hidden parent did not hide descendants");
}

void verifyTieAndRange() {
    Scene scene("ties");
    auto asset = std::make_shared<MeshAsset>();
    triangle(*asset, {0, 0, 0});
    triangle(*asset, {0, 0, 0});
    require(asset->rebuildGeometry(), "could not build coincident triangles");
    auto a = std::make_unique<SceneNode>();
    auto b = std::make_unique<SceneNode>();
    auto& first = addSlot(*a, asset);
    auto& second = addSlot(*a, asset);
    addSlot(*b, asset);
    const auto id = a->getId();
    require(a->swapMeshes(first.slotId(), second.slotId()) &&
        scene.attach(std::move(b)) && scene.attach(std::move(a)), "could not reverse traversal order");
    const auto cast = [&] { return compare(scene, {0, 0, -3}, {0, 0, 2}).value(); };
    const auto hit = cast();
    require(hit.node == id && hit.slot == first.slotId() && hit.face == 0, "unstable tie on back face");
    require(compare(scene, {0, -1, 0}, {0, 0, 5}).value().distance == 0, "ray origin on edge was excluded");
    first.range = MeshRange{3, 3};
    require(cast().face == 1, "face index was relative to the range");
    first.range = MeshRange{3, 0};
    require(cast().slot == second.slotId(), "empty range was picked as a whole mesh");
    first.range = MeshRange{3, 6};
    require(cast().slot == second.slotId(), "accepted out-of-bounds range");
}

void verifySlopedFaces() {
    // 三个顶点都在 z=x+y 平面。原点恰好在面内，循环改写索引不应改变距离。
    Scene scene("sloped");
    auto asset = std::make_shared<MeshAsset>();
    asset->vertices = {{{-1, -1, -2}}, {{1, 0, 1}}, {{0, 3, 3}}};
    asset->indices = {0, 1, 2};
    require(asset->rebuildGeometry(), "sloped triangle failed");
    auto node = std::make_unique<SceneNode>();
    auto& mesh = addSlot(*node, asset);
    require(scene.attach(std::move(node)), "sloped triangle not attached");
    require(compare(scene, {0, 0, 0}, {0, 0, 1}).value().distance == 0, "lost origin on slope");
    auto rotated = std::make_shared<MeshAsset>(*asset);
    rotated->vertices[2].position = {0, 2, 2};
    rotated->indices = {0, 1, 2, 1, 2, 0};
    require(rotated->rebuildGeometry(), "cyclic triangle failed");
    mesh.source = rotated;
    mesh.localBounds = rotated->localBounds;
    require(compare(scene, {0, 0, -1}, {0, 0, 1}).value().face == 0, "cyclic indices broke tie");
    require(!scene.pickRay({0, 0, 1.e-10}, {0, 0, 1}), "accepted triangle behind origin");
}

void verifyPerspectiveRay() {
    CameraView camera;
    camera.projection = glm::perspectiveRH_NO(glm::radians(90.f), 2.f, 1.f, 10.f);
    glm::vec3 origin, direction;
    require(camera.screenRay({400, 200}, {800, 400}, origin, direction) &&
        glm::distance(origin, glm::vec3(0, 0, -1)) < 1.e-5f &&
        glm::distance(direction, glm::vec3(0, 0, -1)) < 1.e-5f, "center ray must start on near plane");
    // 近平面半宽 2、半高 1。向右 200、向上 50 像素对应 (1, 1/4)，两轴偏移不同可检出轴互换。
    require(camera.screenRay({600, 150}, {800, 400}, origin, direction) &&
        glm::distance(origin, glm::vec3(1, .25f, -1)) < 1.e-5f &&
        glm::distance(direction, glm::vec3(4, 1, -4) / std::sqrt(33.f)) < 1.e-5f, "incorrect off-center ray");
    require(!camera.screenRay({0, 0}, {0, 400}, origin, direction) &&
        !camera.screenRay({0, 0}, {800, 0}, origin, direction), "accepted empty viewport");
}

void verifyScreenLimits() {
    Scene scene("clip limits");
    auto asset = std::make_shared<MeshAsset>();
    triangle(*asset, {0, 0, 0});
    require(asset->rebuildGeometry(), "clip fixture failed");
    auto node = std::make_unique<SceneNode>();
    auto& transform = node->getTransform();
    addSlot(*node, asset);
    require(scene.attach(std::move(node)), "clip fixture not attached");
    const auto screen = [&](float x, float y) { return scene.pickFace(CameraView{}, {x, y}, {64, 32}); };
    transform.setLocalPosition({0, 0, 2});
    require(scene.pickRay({0, 0, -1}, {0, 0, 1}) && !screen(32, 16), "screen pick crossed far plane");
    transform.setLocalPosition({0, 0, 1});
    transform.setLocalScale({8, 8, 1});
    require(screen(32, 16) && screen(0, 0) && screen(63.5f, 31.5f) &&
        !screen(-.5f, 16) && !screen(64, 16) && !screen(32, -.5f) && !screen(32, 32),
        "viewport limits or far boundary incorrect");
    transform.setLocalPosition({0, 0, .9f});
    require(screen(32, 16).has_value(), "in-frustum point missed");
    auto& background = *scene.getRootChildren().front();
    background.setPickable(false);
    require(!screen(32, 16) && !scene.pickViewport(CameraView{}, {32, 16}, {64, 32}),
        "a background-only view did not return an empty pick");
    background.setPickable(true);
    transform.setLocalPosition({0, 0, -2});
    require(!screen(32, 16), "point before near clip selected");
}

void verifyTree() {
    Scene scene("BVH");
    auto asset = std::make_shared<MeshAsset>();
    for (unsigned i = 0; i < 256; ++i) {
        const auto cell = i * 73 % 256;
        triangle(*asset, {3.f * (cell % 16), 3.f * (cell / 16), .1f * (i % 5)});
    }
    require(asset->rebuildGeometry(), "could not build grid hierarchy");
    auto node = std::make_unique<SceneNode>();
    auto& mesh = addSlot(*node, asset);
    auto& transform = node->getTransform();
    transform.setLocalPosition({5, -7, 3});
    transform.setLocalScale({-1.5f, .7f, 2.8f});
    transform.setLocalRotation({19, -27, 33});
    require(scene.attach(std::move(node)), "could not attach grid");
    const glm::dmat4 world(transform.getLocalMatrix());
    // 按原始面号逐个命中，覆盖空间划分打乱后的索引、斜射和镜像变换下的正反面。
    for (unsigned i = 0; i < 256; ++i) {
        const auto local = glm::dvec3(asset->vertices[3 * i].position) + glm::dvec3(1.16, .8, 0);
        const auto target = glm::dvec3(world * glm::dvec4(local, 1));
        const auto delta = glm::dvec3(world * glm::dvec4(.12, -.07, i % 2 ? 2.0 : -2.0, 0));
        require(compare(scene, target + delta, -delta).value().face == i, "lost original face in BVH");
    }
    mesh.range = MeshRange{3 * 70, 3 * 90};
    for (unsigned i : {69, 70, 159, 160}) {
        const auto local = glm::dvec3(asset->vertices[3 * i].position) + glm::dvec3(1, 1, 0);
        const auto target = glm::dvec3(world * glm::dvec4(local, 1));
        const auto delta = glm::dvec3(world[2]);
        require(bool(compare(scene, target + delta, -delta)) == (i >= 70 && i < 160), "incorrect range boundary");
    }
}
}

int main() try {
    verifyProjectedLod();
    realtimerenderingengine::verifyMeshBasis();
    verifyHoleAndRebuild();
    verifyWorldDistance();
    verifyTieAndRange();
    verifySlopedFaces();
    verifyPerspectiveRay();
    verifyScreenLimits();
    verifyTree();
    std::cout << "World triangle reference matched all 256 mirrored faces, ranges, ties and edits\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
