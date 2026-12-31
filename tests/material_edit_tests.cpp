#include <Application/MaterialEditing.h>
#include <Assets/AssetTypes.h>
#include <iostream>
#include <limits>
#include <cmath>
#include <stdexcept>

using namespace realtimerenderingengine;

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void verifyImplicitBase() {
    Mesh mesh;
    auto base = std::make_shared<MaterialAsset>();
    base->material.diffuseColor = glm::vec3(1, 0, 0);
    mesh.publishSourceMaterial({}, std::make_shared<MaterialInstance>(base));
    require(mesh.setMaterialOverride("roughness", .25f) &&
        mesh.resolvedMaterial().diffuseColor == base->material.diffuseColor, "write lost implicit base");
    Mesh copy = mesh;
    require(copy.ensureMaterialInstance().overrides.set("roughness", .5f) &&
        copy.materialInstance()->baseMaterial == base && mesh.resolvedMaterial().roughness == .25f &&
        copy.resolvedMaterial().roughness == .5f, "detaching lost implicit base");
    copy.resetMaterialInstance();
    require(copy.effectiveMaterialAsset() == base && !copy.hasMaterialOverrides(), "reset lost implicit base");
    mesh.publishSourceMaterial(std::make_shared<MaterialAsset>());
    require(mesh.setMaterialOverride("opacity", .75f) && mesh.materialInstance()->baseMaterial == mesh.effectiveMaterialAsset(),
        "implicit base displaced explicit asset");
}

void verifyBindingPublication() {
    Mesh slot;
    auto paint = std::make_shared<MaterialAsset>();
    auto stone = std::make_shared<MaterialAsset>();
    auto local = std::make_shared<MaterialInstance>(paint);
    require(slot.publishSourceMaterial(paint), "source binding failed");
    const auto original = slot.materialBindingRevision();
    require(slot.publishMaterialInstance(local) && slot.materialBindingRevision() == original,
        "editing overrides invalidated the base binding");
    auto foreign = std::make_shared<MaterialInstance>(stone);
    require(!slot.publishMaterialInstance(foreign) && !slot.publishMaterialBinding(paint, foreign) &&
        !slot.publishSourceMaterial(paint, foreign) && slot.materialInstance() == local &&
        slot.effectiveMaterialAsset() == paint && !slot.hasMaterialBindingOverride() &&
        slot.materialBindingRevision() == original, "foreign override partially replaced the binding");
    require(slot.publishMaterialBinding(stone, foreign) && slot.originalMaterialAsset() == paint &&
        slot.materialBindingRevision() == original + 1, "rebind did not invalidate previous requests");
    require(!slot.publishSourceMaterial(paint, foreign) && slot.hasMaterialBindingOverride() &&
        slot.originalMaterialAsset() == paint && slot.effectiveMaterialAsset() == stone &&
        slot.materialInstance() == foreign, "invalid reimport erased the prior base");
}

void verifyMixedTargets() {
    Scene scene("mixed");
    EditHistory history;
    auto base = std::make_shared<MaterialAsset>();
    auto a = std::make_unique<SceneNode>("explicit");
    auto b = std::make_unique<SceneNode>("implicit");
    a->addMesh(std::make_unique<Mesh>());
    b->addMesh(std::make_unique<Mesh>());
    auto& explicitMesh = *a->getMeshes().front();
    auto& implicitMesh = *b->getMeshes().front();
    explicitMesh.publishSourceMaterial(base);
    implicitMesh.publishSourceMaterial({}, std::make_shared<MaterialInstance>(base));
    require(implicitMesh.setMaterialOverride("opacity", .5f) && scene.attach(std::move(a)) &&
        scene.attach(std::move(b)), "mixed scene failed");
    auto shared = MaterialTarget::capture(scene, implicitMesh, MaterialScope::Shared).value();
    auto instance = MaterialTarget::capture(scene, implicitMesh, MaterialScope::Instance).value();
    auto other = MaterialTarget::capture(scene, explicitMesh, MaterialScope::Shared).value();
    require(other.affectedNodes(scene).size() == 2 && shared.affectedNodes(scene).size() == 2 &&
        editMaterial(history, scene, shared, {{"roughness", .25f}}) &&
        explicitMesh.resolvedMaterial().roughness == .25f, "implicit asset excluded");
    require(resetMaterialOverrides(history, scene, instance) && shared.affectedNodes(scene).size() == 2 &&
        history.undo(scene) && history.undo(scene) && implicitMesh.resolvedMaterial().roughness == 1.f,
        "reset changed effective identity");
    implicitMesh.publishSourceMaterial(std::make_shared<MaterialAsset>());
    require(!history.redo(scene) && !shared.resolve(scene) && other.affectedNodes(scene).size() == 1,
        "explicit version did not displace implicit target");
}

void verifySavePoint() {
    Scene scene("save point");
    EditHistory history;
    auto node = std::make_unique<SceneNode>("sample");
    auto mesh = std::make_unique<Mesh>();
    const auto material = std::make_shared<MaterialAsset>();
    material->material.roughness = 1.f;
    mesh->publishSourceMaterial(material);
    auto& attached = *mesh;
    node->addMesh(std::move(mesh));
    require(scene.attach(std::move(node)), "save point fixture could not attach");
    const auto target = MaterialTarget::capture(scene, attached, MaterialScope::Shared).value();
    const auto roughness = [&](float value, bool continuing = false) {
        return editMaterial(history, scene, target, {{"roughness", value}}, continuing);
    };

    require(history.atSavePoint() && roughness(.7f) && !history.atSavePoint(), "first edit did not leave save point");
    history.markSaved();
    require(roughness(.8f, true) && !history.atSavePoint() && history.undo(scene) &&
        history.atSavePoint() && material->material.roughness == .7f,
        "continued gesture erased the saved value");
    require(history.redo(scene) && !history.atSavePoint() && material->material.roughness == .8f &&
        history.undo(scene) && history.undo(scene) && !history.atSavePoint() &&
        roughness(.6f) && !history.atSavePoint() && !history.canRedo(),
        "new branch matched a discarded save point at the same depth");

    history.markSaved();
    for (int i = 1; i <= 256; ++i)
        require(editMaterial(history, scene, target, {{"thickness", float(i)}}), "could not fill checkpoint history");
    // 最早的命令已淘汰，撤销剩下的所有命令还能到达保存点。
    for (int i = 0; i < 256; ++i) require(history.undo(scene), "checkpoint undo failed");
    require(!history.canUndo() && history.atSavePoint(), "eviction lost the state immediately before retained commands");
    for (int i = 0; i < 256; ++i) require(history.redo(scene), "checkpoint redo failed");
    require(editMaterial(history, scene, target, {{"thickness", 257.f}}), "checkpoint eviction edit failed");
    for (int i = 0; i < 256; ++i) require(history.undo(scene), "evicted checkpoint undo failed");
    require(!history.canUndo() && !history.atSavePoint() && material->material.transmissionThickness == 1.f,
        "new history base matched an unreachable save point");
    history.clear();
    require(!history.canUndo() && !history.canRedo() && !history.atSavePoint(), "discarding history marked dirty state clean");
}

void run() {
    Scene scene("editing");
    EditHistory history;
    auto asset = std::make_shared<MaterialAsset>();
    auto source = std::make_shared<MeshAsset>();
    source->material = asset;
    source->materialKey = "model/material/body";
    auto add = [&](const char* name) {
        auto node = std::make_unique<SceneNode>(name);
        auto* result = node.get();
        for (int i = 0; i < 2; ++i) {
            auto mesh = std::make_unique<Mesh>();
            mesh->publishSourceMaterial(asset);
            mesh->source = source;
            node->addMesh(std::move(mesh));
        }
        require(scene.attach(std::move(node)), "attach failed");
        return result;
    };
    auto* a = add("same");
    auto* b = add("same");
    b->setVisible(false);
    auto& mesh = *a->getMeshes()[1];
    auto shared = MaterialTarget::capture(scene, mesh, MaterialScope::Shared).value();
    auto instance = MaterialTarget::capture(scene, mesh, MaterialScope::Instance).value();
    // 面板锁定后，主选可以移到同名同材质的另一节点。沿用已知槽时仍须严格区分所属节点。
    const auto selected = MeshTarget::capture(scene, *a, mesh);
    require(MaterialTarget::capture(scene, selected, MaterialScope::Instance).value().sameTarget(instance) &&
        MaterialTarget::capture(scene, selected, MaterialScope::Shared).value().sameTarget(shared) &&
        !MaterialTarget::capture(scene, MeshTarget::capture(scene, *b, mesh), MaterialScope::Instance),
        "located material slot lost its owner or scope");
    require(shared.assetKey() == source->materialKey && shared.affectedNodes(scene).size() == 2 &&
        instance.affectedNodes(scene) == std::vector<SceneNode::Id>{a->getId()}, "wrong affected objects");
    auto& oldSlot = *b->getMeshes().back();
    const auto oldTarget = MeshTarget::capture(scene, *b, oldSlot);
    auto removed = MaterialTarget::capture(scene, oldTarget, MaterialScope::Instance).value();
    require(editMaterial(history, scene, removed, {{"opacity", .4f}}), "slot edit failed");
    auto replacement = std::make_unique<Mesh>(oldSlot);
    require(b->removeMesh(oldSlot.slotId()), "could not remove edited slot");
    b->addMesh(std::move(replacement));
    require(!removed.resolve(scene) && !MaterialTarget::capture(scene, oldTarget, MaterialScope::Instance) &&
        !history.undo(scene) && history.canUndo() &&
        b->getMeshes().back()->resolvedMaterial().opacity == .4f, "undo edited replacement slot");
    b->getMeshes().back()->resetMaterialInstance();
    history.clear();
    const glm::vec3 red(1, 0, 0);
    require(editMaterial(history, scene, instance, {{"baseColor", red}, {"map.normal", MaterialTexture{}},
        {"opacity", 1.f}}), "batch failed");
    require(mesh.resolvedMaterial().diffuseColor == red && !a->getMeshes()[0]->hasMaterialOverrides() &&
        !b->getMeshes()[1]->hasMaterialOverrides(), "wrong slot edited");
    require(editMaterial(history, scene, shared, {{"opacity", .5f}, {"roughness", .25f}}) &&
        mesh.resolvedMaterial().opacity == 1 && mesh.resolvedMaterial().roughness == .25f, "bad inheritance");
    require(editMaterial(history, scene, instance, {{"opacity", std::nullopt}}) &&
        mesh.resolvedMaterial().opacity == .5f && history.undo(scene) && mesh.resolvedMaterial().opacity == 1,
        "single reset lost same-value override");
    require(!editMaterial(history, scene, shared, {{"roughness", .75f}, {"opacity", 2.f}}) &&
        !editMaterial(history, scene, shared, {{"roughness", .75f}, {"roughness", .5f}}) &&
        asset->material.roughness == .25f && history.canRedo(), "failed edit changed state");
    require(resetMaterialOverrides(history, scene, instance) && !mesh.hasMaterialOverrides() &&
        !history.canRedo() && history.undo(scene) && mesh.materialInstance()->overrides.find("map.normal") &&
        mesh.resolvedMaterial().diffuseColor == red, "batch undo lost overrides");
    require(history.undo(scene) && history.undo(scene) && !mesh.hasMaterialOverrides() &&
        history.redo(scene) && history.redo(scene), "history traversal failed");

    Scene other("editing");
    auto detached = scene.detach(a);
    require(!history.undo(scene) && !history.undo(other) && !instance.resolve(scene) &&
        !MaterialTarget::capture(scene, selected, MaterialScope::Instance) &&
        !MaterialTarget::capture(other, selected, MaterialScope::Instance) &&
        asset->material.opacity == .5f, "stale target was modified");
    require(scene.attach(std::move(detached)) && history.undo(scene), "failed undo moved cursor");
    mesh.publishSourceMaterial(std::make_shared<MaterialAsset>());
    require(!history.redo(scene) && !shared.resolve(scene), "late edit crossed asset version");
    const auto rebound = MaterialTarget::capture(scene, selected, MaterialScope::Shared).value();
    require(rebound.resolve(scene) == &mesh && !rebound.sameTarget(shared), "located slot reused stale material");
    mesh.publishSourceMaterial(asset);
    asset->material.opacity = .125f;
    require(!history.redo(scene) && asset->material.opacity == .125f, "redo overwrote external edit");
    history.clear();

    // 导入值可能超出编辑器允许的范围。撤销仍应恢复捕获的原值。
    auto imported = asset->material;
    imported.refractiveIndex = 4.f;
    const auto publishField = [&](std::string_view field) {
        MaterialOverrides captured;
        captured.capture(field, imported);
        mesh.publishMaterialOverrides(std::move(captured));
    };
    publishField("ior");
    require(resetMaterialOverrides(history, scene, instance) && history.undo(scene) &&
        mesh.resolvedMaterial().refractiveIndex == 4.f, "imported restore rejected");

    history.clear();
    b->addMesh(std::make_unique<Mesh>(mesh));
    const auto& copy = *b->getMeshes().back();
    require(copy.materialInstance() == mesh.materialInstance(), "copy did not exercise shared instance");
    const auto originalColor = copy.resolvedMaterial().diffuseColor;
    require(editMaterial(history, scene, instance, {{"baseColor", red}}) &&
        copy.resolvedMaterial().diffuseColor == originalColor && mesh.resolvedMaterial().diffuseColor == red &&
        history.undo(scene) && copy.resolvedMaterial().diffuseColor == originalColor &&
        history.redo(scene) && copy.resolvedMaterial().diffuseColor == originalColor, "edit leaked to copied mesh");

    history.clear();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    asset->material.roughness = nan;
    require(!editMaterial(history, scene, shared, {{"roughness", nan}}) &&
        editMaterial(history, scene, shared, {{"roughness", .5f}}) && history.undo(scene) &&
        std::isnan(asset->material.roughness) && history.redo(scene) && asset->material.roughness == .5f,
        "invalid imported scalar could not be repaired");
    imported = asset->material;
    imported.diffuseColor.g = nan;
    publishField("baseColor");
    require(!editMaterial(history, scene, instance, {{"baseColor", imported.diffuseColor}}) &&
        resetMaterialOverrides(history, scene, instance) && history.undo(scene) &&
        std::isnan(mesh.resolvedMaterial().diffuseColor.g) && history.redo(scene) && !mesh.hasMaterialOverrides(),
        "invalid imported vector could not be reset");
    require(history.undo(scene), "could not restore imported vector");
    imported.diffuseColor.r = .5f;
    publishField("baseColor");
    require(!history.redo(scene), "NaN hid a different component change");

    history.clear();
    require(editMaterial(history, scene, shared, {{"roughness", .7f}}) &&
        editMaterial(history, scene, shared, {{"roughness", .8f}}, true) &&
        history.undo(scene) && asset->material.roughness == .5f && !history.canUndo() &&
        history.redo(scene) && asset->material.roughness == .8f, "drag was not one undo step");
    asset->material.roughness = .4f;
    require(editMaterial(history, scene, shared, {{"roughness", .6f}}, true) &&
        history.undo(scene) && asset->material.roughness == .4f, "gesture absorbed external change");
    history.clear();
    for (int i = 1; i <= 257; ++i)
        require(editMaterial(history, scene, shared, {{"thickness", float(i)}}), "history fill failed");
    for (int i = 0; i < 256; ++i) require(history.undo(scene), "bounded undo failed");
    require(!history.canUndo() && asset->material.transmissionThickness == 1.f, "history evicted wrong command");
}
}

int main() try {
    verifyImplicitBase();
    verifyBindingPublication();
    verifyMixedTargets();
    verifySavePoint();
    run();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
