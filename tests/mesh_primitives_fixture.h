#pragma once

#include <Application/MaterialEditing.h>
#include "mesh_upload_fixture.h"
#include <Assets/AssetManager.h>
#include <Assets/AssetTypes.h>
#include <Base/Camera.h>
#include <Renderer/RenderQueue.h>
#include <Renderer/RenderQueueBuilder.h>
#include <Renderer/Renderer.h>
#include <Renderer/SceneExtraction.h>
#include <algorithm>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>

namespace realtimerenderingengine {

inline void verifyMeshSlotCommands(const ModelAsset& original, const ModelAsset& reordered) {
    const auto check = [](bool ok, const char* message) {
        if (!ok) throw std::runtime_error(message);
    };
    Scene scene("slot commands");
    EditHistory history;
    auto root = Scene::instantiateModel(original);
    auto* node = root.get();
    check(node && scene.attach(std::move(root)), "could not attach slot command fixture");
    auto& panel = *node->getMeshes().at(0);
    auto& window = *node->getMeshes().at(1);
    auto& spare = *node->getMeshes().at(2);
    const auto pick = [&](double x) { return scene.pickRay({x, 0, 2}, {0, 0, -1}); };

    // 隔离时目标本身已隐藏。撤销须还原每个槽的旧状态，也不能改动另一节点的隐藏标记。
    auto other = Scene::instantiateModel(original);
    other->setVisible(false);
    auto* hidden = other.get();
    spare.visible = false;
    check(scene.attach(std::move(other)) && setMeshVisible(history, scene, panel, false) &&
        !setMeshVisible(history, scene, panel, false) && !pick(-.625) && pick(.625),
        "hiding a mesh affected its visible sibling");
    check(isolateMesh(history, scene, panel) && panel.visible && !window.visible && !spare.visible &&
        node->isVisibleSelf() && !hidden->isVisibleSelf() && !hidden->getMeshes()[0]->visible &&
        pick(-.625) && !pick(.625) && extractRenderFrameInput(scene).instances.size() == 1,
        "isolation changed node visibility or left another slot visible");
    auto detached = scene.detach(hidden);
    check(detached && !history.undo(scene) && history.canUndo() && panel.visible && !window.visible &&
        scene.attach(std::move(detached)), "missing isolation target caused a partial undo");
    check(node->swapMeshes(panel.slotId(), window.slotId()) && history.undo(scene) &&
        !panel.visible && window.visible && !spare.visible && !hidden->isVisibleSelf() &&
        hidden->getMeshes()[0]->visible && history.redo(scene) && panel.visible && !window.visible &&
        history.undo(scene) && history.undo(scene) && panel.visible && window.visible && !spare.visible,
        "isolation or visibility undo followed display order");
    check(scene.detach(hidden) != nullptr, "could not detach hidden fixture");

    const auto before = extractRenderFrameInput(scene);
    check(setMeshLod(history, scene, panel, 1) && !pick(-.625) && pick(0).value().face == 3 &&
        !setMeshLod(history, scene, panel, 2) && panel.lod() == 1 && panel.range == MeshRange{9, 3},
        "LOD command picked the wrong face or accepted an absent level");
    const auto after = extractRenderFrameInput(scene, before);
    check(after.meshEditRevision != before.meshEditRevision && after.instances.size() == 2 &&
        after.instances[0].previousWorldMatrix && !after.instances[1].previousWorldMatrix &&
        history.undo(scene) && pick(-.625).value().face == 0 && !pick(0) &&
        history.redo(scene) && !pick(-.625) && pick(0).value().face == 3,
        "LOD change kept a stale pose or failed to restore picking");

    // 所有槽暂时都在使用油漆，仍然可以从玻璃槽的原始绑定恢复玻璃材质。
    const auto paint = panel.effectiveMaterialAsset();
    const auto glass = window.effectiveMaterialAsset();
    check(setMeshMaterial(history, scene, window, paint) && window.originalMaterialAsset() == glass &&
        setMeshMaterial(history, scene, window, glass) && !window.hasMaterialBindingOverride() &&
        window.effectiveMaterialAsset() == glass, "could not restore an unused original material");

    // 红色只属于玻璃实例。面板切到玻璃材质时应只带上面板自己的粗糙度覆盖。
    const auto paintTarget = MaterialTarget::capture(scene, panel, MaterialScope::Instance).value();
    const glm::vec3 red(1, 0, 0);
    check(window.setMaterialOverride("baseColor", red) &&
        editMaterial(history, scene, paintTarget, {{"roughness", .25f}}), "material command setup failed");
    const auto previous = panel.materialInstance();
    check(!setMeshMaterial(history, scene, panel, std::make_shared<MaterialAsset>()) &&
        !setMeshMaterial(history, scene, panel, paint) && setMeshMaterial(history, scene, panel, glass) &&
        panel.originalMaterialAsset() == paint && panel.effectiveMaterialAsset() == glass &&
        panel.materialInstance() && panel.materialInstance()->baseMaterial == glass && previous && previous->baseMaterial == paint &&
        panel.resolvedMaterial().roughness == .25f && panel.resolvedMaterial().diffuseColor == glass->material.diffuseColor &&
        !paintTarget.resolve(scene) && window.resolvedMaterial().diffuseColor == red,
        "material reassignment confused the source, overrides or previous frame");
    const auto glassTarget = MaterialTarget::capture(scene, panel, MaterialScope::Instance).value();
    check(editMaterial(history, scene, glassTarget, {{"roughness", .75f}}) &&
        node->swapMeshes(panel.slotId(), window.slotId()) && history.undo(scene) &&
        panel.resolvedMaterial().roughness == .25f && history.undo(scene) &&
        panel.effectiveMaterialAsset() == paint && paintTarget.resolve(scene) == &panel &&
        !glassTarget.resolve(scene) && history.undo(scene) && !panel.hasMaterialOverrides() &&
        history.redo(scene) && history.redo(scene) && history.redo(scene) &&
        panel.effectiveMaterialAsset() == glass && panel.resolvedMaterial().roughness == .75f &&
        window.resolvedMaterial().diffuseColor == red && window.resolvedMaterial().roughness == glass->material.roughness,
        "mixed material commands failed across reassignment and slot reordering");
    check(scene.refreshModel(reordered) == 2 && panel.source == original.meshes[0] &&
        panel.effectiveMaterialAsset() == glass && panel.originalMaterialAsset() == paint &&
        panel.resolvedMaterial().roughness == .75f && panel.lod() == 1 && pick(0).value().face == 3 &&
        window.source == reordered.meshes[0] && window.effectiveMaterialAsset() != glass,
        "reimport overwrote a manually bound material or blocked an independent slot");
}

inline void verifyMeshPrimitives(AssetManager& assets, RenderContext& context) {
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
    reject([](MeshAsset& mesh) { mesh.primitives[0].levels[1].geometricError = -1.f; });
    reject([](MeshAsset& mesh) { mesh.primitives[0].levels[0].geometricError = .2f; });
    reject([](MeshAsset& mesh) { mesh.primitives[0].levels[1].geometricError = std::numeric_limits<float>::infinity(); });
    for (MeshRange bad : {MeshRange{1, 3}, MeshRange{9, 4}, MeshRange{9, 6},
        MeshRange{(std::numeric_limits<std::uint32_t>::max)(), 3}}) {
        reject([bad](MeshAsset& mesh) { mesh.primitives[0].levels[1].range = bad; });
    }

    const auto publish = [&](MeshAsset candidate, const char* resourceKey) {
        check(candidate.rebuildGeometry(), "primitive rebuild failed");
        candidate.resource = mesh_test::upload(assets, resourceKey, candidate);
        check(candidate.resource != nullptr, "primitive resource unavailable");
        auto model = std::make_shared<ModelAsset>();
        model->root = std::make_shared<ModelNodeAsset>();
        model->root->meshIndices.push_back(0);
        model->materials = {candidate.materials.at("paint"), candidate.materials.at("glass")};
        model->meshes.push_back(std::make_shared<MeshAsset>(std::move(candidate)));
        return model;
    };
    {
        auto automatic = source;
        automatic.primitives[0].levels[1].geometricError = .625f;
        auto model = publish(automatic, "test:projected-lod");
        Scene levelsScene("automatic levels");
        auto instance = Scene::instantiateModel(*model);
        const auto& panel = *instance->getMeshes().front();
        check(levelsScene.attach(std::move(instance)), "LOD test scene");
        const glm::ivec2 originalSize(context.windowsWidth, context.windowsHeight);
        Renderer renderer(context, assets);
        renderer.resize(100, 100);
        Camera camera;
        camera.setVerticalFov(90.f);
        RenderFrameOptions options;
        options.lodErrorPixels = 2.f;
        // 误差为 31.25 / 距离。历史只在相同视口连续提交时生效。
        const auto draw = [&](float distance, unsigned slot, bool coarse) {
            options.viewId.slot = slot;
            camera.setPosition({0, 0, distance});
            auto result = renderer.renderFrame(levelsScene, camera, options);
            check(result.color && result.lodCandidates == 1 && result.simplifiedItems == unsigned(coarse) &&
                renderer.getRenderStats().visibleTriangles == (coarse ? 2u : 3u), "wrong projected LOD in GL queue");
            check(panel.lod() == 0 && panel.range == MeshRange{0, 6} && levelsScene.pickRay({-.625, 0, 2}, {0, 0, -1}),
                "view-dependent LOD overwrote the editable scene");
        };
        draw(24, 1, true);
        draw(15, 1, true);
        draw(15, 2, false);
        options.resetMotionHistory = true;
        draw(15, 1, false);
        options.lodErrorPixels = 0.f;
        draw(24, 1, false);
        renderer.resize(originalSize.x, originalSize.y);
    }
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
        panel.geometryAsset()->resource == window.geometryAsset()->resource && panel.geometryAsset()->resource == original->meshes[0]->resource,
        "primitive identity, material or shared geometry lost");
    const auto queueMatches = [&](MeshRange opaque, MeshRange transparent) {
        RenderQueue queue;
        RenderQueueBuilder{}.build(extractRenderFrameInput(scene), CameraView{}, queue);
        check(queue.stats.submittedItems == 2 && queue.stats.visibleTriangles == (opaque.indexCount + transparent.indexCount) / 3 &&
            queue.opaqueOrder.size() == 1 && queue.opaqueItems()[0].range == opaque &&
            queue.opaqueItems()[0].materialAsset == panel.effectiveMaterialAsset() &&
            queue.transparentOrder.size() == 1 && queue.transparentItems()[0].range == transparent &&
            queue.transparentItems()[0].materialAsset == window.effectiveMaterialAsset() &&
            queue.shadowOrder == queue.opaqueOrder && queue.shadowCasters()[0].range == opaque && queue.items.size() == 2,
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
        !panel.selectLod(2) && panel.lod() == 1 && panel.range == MeshRange{9, 3} &&
        panel.localBounds.min == levels[1].bounds.min && panel.localBounds.max == levels[1].bounds.max &&
        !scene.pickRay({-.625, 0, 2}, {0, 0, -1}) && pick(0, panel, 3),
        "LOD selection did not switch bounds, range and picking together");
    queueMatches({9, 3}, {6, 3});
    // 新版本缺少所选级别时，不能先替换几何再发现级别无效。
    const auto revision = panel.geometryRevision;
    const auto candidate = std::make_shared<MeshAsset>(*panel.source);
    check(!panel.publishGeometry(candidate, 2) && panel.geometryAsset() == panel.source &&
        panel.geometryRevision == revision && panel.lod() == 1 && panel.range == MeshRange{9, 3} &&
        panel.localBounds.min == levels[1].bounds.min && panel.localBounds.max == levels[1].bounds.max &&
        pick(0, panel, 3), "invalid geometry publication partially changed the slot");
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
    verifyMeshSlotCommands(*original, *reordered);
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
        panel.lod() == 1 && panel.range == MeshRange{0, 3} && panel.effectiveMaterialAsset() == paint &&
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
        panel.lod() == 1 && panel.range == MeshRange{0, 3} && panel.localBounds.min.x == -.125f &&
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
