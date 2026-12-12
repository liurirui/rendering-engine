#pragma once

#include <Application/MaterialEditing.h>
#include <Assets/AssetManager.h>
#include <Assets/AssetTypes.h>
#include <Base/Camera.h>
#include <Renderer/RenderQueue.h>
#include <Renderer/RenderQueueBuilder.h>
#include <Scene/SceneRendering.h>
#include <algorithm>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>

namespace realtimerenderingengine {

inline void verifyMeshPrimitives(AssetManager& assets) {
    const auto check = [](bool ok, const char* message) {
        if (!ok) throw std::runtime_error(message);
    };
    MeshAsset source;
    source.meshKey = "test:primitive-panel";
    const auto paint = std::make_shared<MaterialAsset>();
    const auto glass = std::make_shared<MaterialAsset>();
    glass->material.alphaMode = MaterialAlphaMode::Blend;
    source.materials = {{"paint", paint}, {"glass", glass}};
    // 左、中、右分别用于面板原级、面板简化级和玻璃。面板原级还含一个重复索引的退化面。
    for (float x : {-.625f, 0.f, .625f}) {
        source.vertices.emplace_back().position = {x - .125f, -.25f, 0};
        source.vertices.emplace_back().position = {x + .125f, -.25f, 0};
        source.vertices.emplace_back().position = {x, .25f, 0};
    }
    source.indices = {0, 1, 2, 0, 0, 2, 6, 7, 8, 3, 4, 5};
    source.primitives = {
        {"panel", "paint", {MeshLevel{{0, 6}}, MeshLevel{{9, 3}}}},
        {"window", "glass", {MeshLevel{{6, 3}}}},
        {"spare", "paint", {MeshLevel{{12, 0}}}}
    };
    check(source.rebuildGeometry(), "valid mesh primitives rejected");
    const auto& levels = source.primitives[0].levels;
    check(source.degenerateFaces == 1 && levels[0].bounds.min.x == -.75f &&
        levels[0].bounds.max.x == -.5f && levels[0].degenerateFaces == 1 &&
        levels[1].bounds.min.x == -.125f && levels[1].bounds.max.x == .125f && levels[1].degenerateFaces == 0 &&
        !source.primitives[2].levels[0].bounds.isValid(), "incorrect per-level bounds or degenerate count");
    const auto reject = [&](const auto& change) {
        auto invalid = source;
        change(invalid);
        check(!invalid.rebuildGeometry(), "invalid primitive published");
    };
    reject([](MeshAsset& mesh) { mesh.primitives[0].id.clear(); });
    reject([](MeshAsset& mesh) { mesh.primitives[1].id = "panel"; });
    reject([](MeshAsset& mesh) { mesh.primitives[1].materialSlot.clear(); });
    reject([](MeshAsset& mesh) { mesh.primitives[1].materialSlot = "missing"; });
    reject([](MeshAsset& mesh) { mesh.materials.at("paint").reset(); });
    reject([](MeshAsset& mesh) { mesh.primitives[0].levels.clear(); });
    for (MeshRange bad : {MeshRange{1, 3}, MeshRange{9, 4}, MeshRange{9, 6},
        MeshRange{(std::numeric_limits<std::uint32_t>::max)(), 3}}) {
        reject([bad](MeshAsset& mesh) { mesh.primitives[0].levels[1].range = bad; });
    }

    const auto publish = [&](MeshAsset candidate, const char* resourceKey) {
        check(candidate.rebuildGeometry(), "primitive rebuild failed");
        candidate.resource = assets.loadMeshResource(resourceKey, candidate);
        check(candidate.resource != nullptr, "primitive resource unavailable");
        auto model = std::make_shared<ModelAsset>();
        model->root = std::make_shared<ModelNodeAsset>();
        model->root->meshIndices.push_back(0);
        model->materials = {candidate.materials.at("paint"), candidate.materials.at("glass")};
        model->meshes.push_back(std::make_shared<MeshAsset>(std::move(candidate)));
        return model;
    };
    Scene scene("mesh primitives");
    // 两次发布借用同一批次中不同元素，所有权相同但网格版本不同。
    auto batch = std::make_shared<std::vector<MeshAsset>>(2);
    const auto original = publish(source, "test:primitives-v1");
    batch->at(0) = *original->meshes[0];
    original->meshes[0] = std::shared_ptr<MeshAsset>(batch, &batch->at(0));
    auto node = Scene::instantiateModel(*original);
    check(node && node->getMeshes().size() == 3, "primitive slots were lost during instantiation");
    auto& panel = *node->getMeshes()[0];
    auto& window = *node->getMeshes()[1];
    auto& spare = *node->getMeshes()[2];
    check(scene.attach(std::move(node)), "could not attach primitive model");
    check(panel.primitiveId == "panel" && panel.materialSlot == "paint" && panel.effectiveMaterialAsset() == paint &&
        window.primitiveId == "window" && window.materialSlot == "glass" && window.effectiveMaterialAsset() == glass &&
        spare.primitiveId == "spare" && spare.range == MeshRange{12, 0} &&
        panel.resource == window.resource && panel.resource == original->meshes[0]->resource,
        "primitive identity, material or shared geometry lost");
    const auto queueMatches = [&](MeshRange opaque, MeshRange transparent) {
        RenderQueue queue;
        RenderQueueBuilder{}.build(extractRenderFrameInput(scene), CameraView{}, queue);
        check(queue.stats.submittedItems == 2 && queue.stats.visibleTriangles == (opaque.indexCount + transparent.indexCount) / 3 &&
            queue.opaqueItems.size() == 1 && queue.opaqueItems.front().range == opaque &&
            queue.opaqueItems.front().materialAsset == panel.effectiveMaterialAsset() &&
            queue.transparentItems.size() == 1 && queue.transparentItems.front().range == transparent &&
            queue.transparentItems.front().materialAsset == window.effectiveMaterialAsset() &&
            queue.shadowCasters.size() == 1 && queue.shadowCasters.front().range == opaque,
            "primitive ranges disagree across forward, transparent and shadow queues");
    };
    const auto pick = [&](double x, const Mesh& mesh, std::uint32_t face) {
        const auto hit = scene.pickRay({x, 0, 2}, {0, 0, -1});
        return hit && hit->slot == mesh.slotId() && hit->face == face;
    };
    queueMatches({0, 6}, {6, 3});
    check(pick(-.625, panel, 0) && !scene.pickRay({0, 0, 2}, {0, 0, -1}) && pick(.625, window, 2),
        "picked an inactive LOD or selected the wrong primitive");
    EditHistory history;
    const auto target = MaterialTarget::capture(scene, panel, MaterialScope::Instance);
    check(target && editMaterial(history, scene, *target, {{"roughness", .25f}}) && panel.selectLod(1) &&
        !panel.selectLod(2) && panel.lod == 1 && panel.range == MeshRange{9, 3} &&
        panel.localBounds.min == levels[1].bounds.min && panel.localBounds.max == levels[1].bounds.max &&
        !scene.pickRay({-.625, 0, 2}, {0, 0, -1}) && pick(0, panel, 3),
        "LOD selection did not switch bounds, range and picking together");
    queueMatches({9, 3}, {6, 3});
    check(target->resolve(scene) == &panel && history.undo(scene) && !panel.hasMaterialOverrides() &&
        history.redo(scene), "switching LOD invalidated the material target");

    // 交换源段顺序并将简化级移到索引首段。面板复用原材质指针，玻璃则换成同槽新版。
    std::swap(source.primitives[0], source.primitives[1]);
    std::rotate(source.indices.begin(), source.indices.begin() + 9, source.indices.end());
    source.primitives[0].levels[0].range = {9, 3};
    source.primitives[1].levels[0].range = {3, 6};
    source.primitives[1].levels[1].range = {0, 3};
    const auto newGlass = std::make_shared<MaterialAsset>(*glass);
    source.materials.at("glass") = newGlass;
    const auto reordered = publish(source, "test:primitives-v2");
    batch->at(1) = *reordered->meshes[0];
    reordered->meshes[0] = std::shared_ptr<MeshAsset>(batch, &batch->at(1));
    for (const auto range : {MeshRange{9, 0}, MeshRange{0, 3}}) {
        Scene manual("manual range");
        auto root = Scene::instantiateModel(*original);
        auto& part = *root->getMeshes().front();
        check(part.selectLod(1) && manual.attach(std::move(root)), "manual range setup failed");
        part.range = range;
        check(manual.refreshModel(*reordered) == 2 && part.source == original->meshes[0] &&
            part.range == range, "reimport overwrote a custom range on a named primitive");
    }
    check(scene.refreshModel(*reordered) == 3 && panel.source == reordered->meshes[0] &&
        panel.lod == 1 && panel.range == MeshRange{0, 3} && panel.effectiveMaterialAsset() == paint &&
        window.effectiveMaterialAsset() == newGlass && window.range == MeshRange{9, 3} &&
        pick(0, panel, 0) && pick(.625, window, 3), "primitive reimport used array position");
    queueMatches({0, 3}, {9, 3});
    const auto current = MaterialTarget::capture(scene, panel, MaterialScope::Instance);
    check(current && !target->sameTarget(*current) && !target->resolve(scene) &&
        !history.undo(scene) && history.canUndo() &&
        panel.resolvedMaterial().roughness == .25f, "stale material command applied to a new mesh version");

    // 面板消失且玻璃改槽。仅备用段仍有完整匹配，原有两个可见槽保留上一版的几何与材质。
    source.primitives.erase(source.primitives.begin() + 1);
    source.primitives[0].materialSlot = "paint";
    const auto changed = publish(source, "test:primitives-v3");
    EditHistory geometryHistory;
    check(editMeshBasis(geometryHistory, scene, assets, panel, MeshEditScope::Shared, MeshBasisMode::Normals, 0) &&
        panel.geometryAsset() == window.geometryAsset() && panel.geometryAsset() == spare.geometryAsset() &&
        panel.geometryAsset() != panel.source && panel.geometryAsset()->bvh != panel.source->bvh &&
        panel.geometryAsset()->primitive("panel")->levels[0].degenerateFaces == 1 &&
        panel.lod == 1 && panel.range == MeshRange{0, 3} && panel.localBounds.min.x == -.125f &&
        window.localBounds.min.x == .5f && !spare.localBounds.isValid() && pick(0, panel, 0) &&
        scene.refreshModel(*changed) == 0 && geometryHistory.undo(scene) && panel.geometryAsset() == panel.source,
        "basis edit lost LOD metadata, allowed a conflicting reimport or failed to restore the source");
    check(scene.refreshModel(*changed) == 1 && scene.refreshModel(*changed) == 0 &&
        spare.source == changed->meshes[0] && panel.source == reordered->meshes[0] &&
        window.source == reordered->meshes[0] && window.effectiveMaterialAsset() == newGlass &&
        panel.resolvedMaterial().roughness == .25f, "missing or reassigned primitive overwrote an existing slot");
    queueMatches({0, 3}, {9, 3});
}

}
