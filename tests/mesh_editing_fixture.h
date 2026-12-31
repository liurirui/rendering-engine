#pragma once

#include <Application/MeshEditing.h>
#include <Application/MaterialEditing.h>
#include <Assets/AssetManager.h>
#include <Assets/AssetTypes.h>
#include <Base/Camera.h>
#include <Renderer/Renderer.h>
#include <Renderer/SceneExtraction.h>
#include <stdexcept>

namespace realtimerenderingengine {

template<class Context>
void verifyMeshEditing(Context& context, AssetManager& assets) {
    const auto check = [](bool ok, const char* message) {
        if (!ok) throw std::runtime_error(message);
    };
    // 左面使用顶点 0、1、4，选面重算应只提交 [0,2) 和 [4,5)。
    MeshAsset data;
    data.hasNormals = true;
    data.vertices = {{{-.8f, -.4f, 0}}, {{-.2f, -.4f, 0}}, {{.2f, -.4f, 0}},
        {{.8f, -.4f, 0}}, {{-.5f, .4f, 0}}, {{.5f, .4f, 0}}};
    for (auto& vertex : data.vertices) vertex.normal = {0, 1, 0};
    data.indices = {0, 1, 4, 2, 3, 5};
    const auto source = assets.loadProceduralMesh("mesh-edit:panel", data);
    check(source && source->bvh, "no editable CPU geometry");
    Scene scene("shared mesh edits");
    const auto paint = std::make_shared<MaterialAsset>();
    const auto add = [&] {
        auto node = std::make_unique<SceneNode>("panel");
        auto mesh = Mesh::fromAsset(source);
        check(mesh != nullptr, "cannot bind editable mesh");
        mesh->publishSourceMaterial(paint);
        node->addMesh(std::move(mesh));
        auto* mounted = node.get();
        check(scene.attach(std::move(node)), "could not attach edit fixture");
        return mounted;
    };
    auto& a = *add()->getMeshes().front();
    auto* second = add();
    auto& b = *second->getMeshes().front();
    b.visible = false;
    const auto pick = [&] {
        auto hit = scene.pickRay({-.5, 0, 2}, {0, 0, -1});
        return hit && hit->face == 0 && hit->slot == a.slotId() && hit->distance == 2;
    };
    check(meshUserCount(scene, a) == 2 && pick(), "hidden mesh not included in edit scope");
    const auto material = MaterialTarget::capture(scene, a, MaterialScope::Instance);
    EditHistory history;
    Renderer renderer(context, assets);
    Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.upscaler = UpscalerMode::NativeTaa;
    options.viewId = {77, 1};
    const auto frame = [&](ViewHistoryStatus expected) {
        const auto output = renderer.renderFrame(scene, camera, options);
        check(output.nativeTaaApplied && output.viewHistoryStatus == expected, "incorrect mesh edit history status");
        if (expected == ViewHistoryStatus::Continuous)
            check(output.temporalFeedback && !output.reprojectedSceneHistory && !output.depthValidatedSceneHistory &&
                !output.colorClippedSceneHistory, "normal TAA retained inspection textures or lost feedback");
        if (expected == ViewHistoryStatus::ExplicitReset)
            check(!output.previousSampling && !output.previousSceneHistory && !output.reprojectedSceneHistory,
                "mesh edits reused the previous image");
    };
    frame(ViewHistoryStatus::FirstFrame);
    frame(ViewHistoryStatus::Continuous);

    const auto edit = [&](MeshEditScope scope, std::uint32_t face) {
        return editMeshBasis(history, scene, assets, a, scope, MeshBasisMode::Normals, face);
    };
    const auto before = extractRenderFrameInput(scene);
    const auto stats = assets.getMeshResourceStats();
    check(edit(MeshEditScope::Instance, 0) && a.source == source && a.geometryAsset() != source &&
        a.geometryAsset()->bvh != source->bvh && a.geometryAsset()->resource != b.geometryAsset()->resource && b.geometryAsset()->resource == source->resource &&
        a.geometryAsset()->vertices[4].normal.z == 1 && a.geometryAsset()->vertices[5].normal.y == 1 &&
        source->vertices[4].normal.y == 1 && meshUserCount(scene, a) == 1 && material && material->resolve(scene) == &a &&
        pick(), "isolated mesh edit changed a sibling, picking or material binding");
    const auto updated = assets.getMeshResourceStats();
    check(updated.patchCount == stats.patchCount + 2 && updated.patchBytes == stats.patchBytes + 3 * sizeof(MeshVertex),
        "disjoint changes were not merged into minimal spans");
    auto active = extractRenderFrameInput(scene, before);
    check(!active.instances.at(0).previousWorldMatrix && before.instances.at(0).meshResource == source->resource,
        "edited geometry reused a motion pose or replaced a captured resource");
    frame(ViewHistoryStatus::ExplicitReset);
    frame(ViewHistoryStatus::Continuous);

    std::weak_ptr<MeshResource> copy = a.geometryAsset()->resource;
    check(history.undo(scene) && a.geometryAsset() == source && history.canRedo() && pick(), "undo lost geometry");
    frame(ViewHistoryStatus::ExplicitReset);
    const auto revision = scene.meshEditRevision();
    context.rejectClone = true;
    check(!edit(MeshEditScope::Shared, 1) && !context.rejectClone && !edit(MeshEditScope::Instance, 2) &&
        scene.meshEditRevision() == revision && !history.canUndo() && history.canRedo() &&
        a.geometryAsset()->resource == b.geometryAsset()->resource && a.geometryAsset() == source && pick(), "failed edit changed the scene or redo branch");
    frame(ViewHistoryStatus::Continuous);
    check(history.redo(scene) && a.geometryAsset()->resource == copy.lock() && history.undo(scene), "redo lost the original GPU version");
    check(edit(MeshEditScope::Shared, 1) && a.geometryAsset()->resource == b.geometryAsset()->resource && a.geometryAsset() == b.geometryAsset() &&
        a.geometryAsset()->vertices[5].normal.z == 1 && a.geometryAsset()->vertices[4].normal.y == 1 &&
        meshUserCount(scene, a) == 2 && !history.canRedo() && !copy.expired(), "shared edit or frame lifetime failed");
    active = {};
    check(copy.expired() && assets.getMeshResourceStats().retiredResources > stats.retiredResources,
        "abandoned geometry retained after last frame release");
    check(history.undo(scene) && a.geometryAsset()->resource == source->resource && b.geometryAsset()->resource == a.geometryAsset()->resource &&
        history.redo(scene) && a.geometryAsset()->resource == b.geometryAsset()->resource && pick(), "shared edit was not reversible");

    // 上传完成后第二个目标撤场。先前找到的第一个目标也不能发布，历史仍指向同一共享版本。
    const auto old = a.geometryAsset();
    std::unique_ptr<SceneNode> detached;
    context.afterGeometry = [&] { detached = scene.detach(second); };
    check(!edit(MeshEditScope::Shared, 0) && detached && a.geometryAsset() == old && b.geometryAsset() == old &&
        !history.undo(scene) && history.canUndo() && a.geometryAsset() == old, "partial publication after detach");
    check(scene.attach(std::move(detached)) && history.undo(scene) && a.geometryAsset() == source &&
        b.geometryAsset() == source, "reattachment did not restore the complete undo target");
}

}
