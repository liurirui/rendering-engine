#include "project_edit_fixture.h"

#include <Application/ProjectDocument.h>
#include <Application/ProjectMaterials.h>
#include <Application/WorkbenchSelection.h>
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Scene/Scene.h>
#include <glm/gtc/matrix_transform.hpp>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace project_edit_tests {
using namespace realtimerenderingengine;

static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

void verifyProjectMaterials(RenderContext& context) {
    const ModelSource source{"tests/fixtures/uv_sampler.gltf"};
    std::string bytes;
    const glm::vec3 red(1, 0, 0);
    MaterialUV uv{1, {-2, .75f}, {.125f, -.5f}, .123456789f};
    {
        AssetManager assets(context, ".");
        auto model = assets.loadModelAsset(source);
        Scene scene("save");
        require(model && scene.attach(Scene::instantiateModel(*model)) && scene.attach(Scene::instantiateModel(*model)),
            "save fixture failed");
        auto nodes = scene.getMeshNodes();
        auto& left = *nodes[0]->getMeshes().front();
        auto& right = *nodes[1]->getMeshes().front();
        auto asset = left.effectiveMaterialAsset();
        ProjectMaterials section;
        require(section.bind(scene, left, "left/0", "paint", *asset->imported) &&
            !section.bind(scene, right, "left/0", "paint", *asset->imported) &&
            !section.bind(scene, right, "right/0", "duplicate", *asset->imported) &&
            section.bind(scene, right, "right/0", "paint", *asset->imported), "binding alias accepted");
        auto embedded = asset->material.diffuseMap;
        auto sampler = embedded->desc().sampler;
        sampler.addressModeV = SamplerAddressMode::MirroredRepeat;
        auto image = assets.loadVariant({assets.textureSource(embedded).value(), true, sampler});
        auto normal = assets.loadTexture2D("resources/textures/wood.png");
        require(image && normal, "project images missing");
        asset->material.roughness = .375f;
        asset->material.emissiveStrength = 21.f;
        asset->material.doubleSided = true;
        asset->material.normalMap = normal;
        require(left.setMaterialOverride("baseColor", red) && left.setMaterialOverride("map.baseColor", image) &&
            left.setMaterialOverride("map.emissive", MaterialTexture{}) && left.setMaterialOverride("uv.baseColor", uv) &&
            left.setMaterialOverride("opacity", asset->material.opacity) && left.setMaterialOverride("emissive", red) &&
            left.setMaterialOverride("shadingModel", ShadingModel::Toon) &&
            left.setMaterialOverride("toon.shadow", glm::vec3(.15f, .2f, .3f)) &&
            left.setMaterialOverride("toon.threshold", .625f) &&
            left.setMaterialOverride("map.toonRamp", normal) &&
            left.setMaterialOverride("map.toonFace", MaterialTexture{}), "override setup failed");
        std::ostringstream out;
        require(section.write(out, scene, assets) && out.str().find("relative") != std::string::npos &&
            out.str().find("external") == std::string::npos, "project did not save portable references");
        bytes = out.str();
    }
    // 新管理器和新场景，按相反顺序绑定。基础值在两次加载间变化，未编辑项应继续继承。
    AssetManager assets(context, ".");
    auto model = assets.loadModelAsset(source);
    Scene scene("open");
    require(model && scene.attach(Scene::instantiateModel(*model)) && scene.attach(Scene::instantiateModel(*model)),
        "open fixture failed");
    auto nodes = scene.getMeshNodes();
    auto& left = *nodes[1]->getMeshes().front();
    auto& right = *nodes[0]->getMeshes().front();
    auto asset = right.effectiveMaterialAsset();
    auto base = *asset->imported;
    base.opacity = .625f;
    ProjectMaterials section;
    EditHistory history;
    require(section.bind(scene, right, "right/0", "paint", base) &&
        section.bind(scene, left, "left/0", "paint", base), "rebind failed");
    auto target = MaterialTarget::capture(scene, right, MaterialScope::Shared).value();
    require(editMaterial(history, scene, target, {{"roughness", .25f}}), "failed to prepare history");
    const auto reject = [&](std::string text) {
        std::istringstream in(text);
        require(!section.restore(in, scene, assets, history) && history.canUndo() && !left.hasMaterialOverrides() &&
            asset->material.roughness == .25f, "invalid document partially applied");
    };
    reject(bytes + "trailing");
    reject(bytes.substr(0, bytes.size() - 4));
    for (const auto& [from, to] : std::vector<std::pair<std::string, std::string>>{
        {"materials 3", "materials 1"}, {"materials 3", "materials 2"}, {"materials 3", "materials 9"}, {"left/0", "other/0"}, {"right/0", "left/0"},
        {"emissiveStrength 21", "emissiveStrength -1"}, {"emissiveStrength 21", "emissiveStrength 2 emissiveStrength 21"},
        {"roughness ", "unknown "}, {"roughness ", "roughness .3 roughness "},
        {"roughness 0.375", "roughness nan"}, {"opacity 1", "opacity 2"},
        {"wood.png", "lost.png"}, {"uv.baseColor 1", "uv.baseColor 2"}}) {
        auto text = bytes;
        text.replace(text.find(from), from.size(), to);
        reject(text);
    }
    std::istringstream validation(bytes);
    require(section.validate(validation, scene, assets) && !left.hasMaterialOverrides() &&
        asset->material.roughness == .25f && history.canUndo(), "validation changed scene or history");
    std::istringstream in(bytes);
    require(section.restore(in, scene, assets, history) && !history.canUndo() && !history.canRedo(),
        "valid material restore failed");
    const auto value = left.resolvedMaterial();
    require(value.diffuseColor == red && right.resolvedMaterial().diffuseColor != red &&
        value.emissiveColor == red && value.emissiveStrength == 21.f &&
        !left.materialInstance()->overrides.find("emissiveStrength") &&
        value.roughness == .375f && value.doubleSided && value.shadingModel == ShadingModel::Toon &&
        value.toonShadowColor == glm::vec3(.15f, .2f, .3f) && value.toonThreshold == .625f &&
        bool(value.toonRamp) && value.toonRamp->desc().format == TextureFormat::RGBA8_UNorm &&
        !value.toonFaceMask && left.materialInstance()->overrides.find("map.toonFace") &&
        value.opacity == 1.f && right.resolvedMaterial().opacity == .625f && !right.hasMaterialOverrides() &&
        value.baseColorUV == uv && !value.emissiveMap && left.materialInstance()->overrides.find("map.emissive") &&
        value.diffuseMap->desc().sampler.wrapV() == SamplerAddressMode::MirroredRepeat &&
        value.normalMap->desc().format == TextureFormat::RGBA8_UNorm, "saved material values lost");
    require(editMaterial(history, scene, target, {{"roughness", .85f}}) &&
        left.resolvedMaterial().roughness == .85f && right.resolvedMaterial().roughness == .85f &&
        history.undo(scene) && left.resolvedMaterial().roughness == .375f, "inheritance broke after open");
    auto removed = scene.detach(nodes[1]);
    std::istringstream stale(bytes);
    require(removed && !section.restore(stale, scene, assets, history) && history.canRedo(),
        "deleted object restored to another slot");
}

void checkMaterialPreview(AssetManager& assets) {
    Scene scene("Material gestures");
    const auto asset = std::make_shared<MaterialAsset>();
    const glm::vec3 white(1), red(1, 0, 0), green(0, 1, 0);
    asset->material.diffuseColor = white;
    const auto add = [&](const char* name) {
        auto node = std::make_unique<SceneNode>(name);
        auto mesh = std::make_unique<Mesh>();
        mesh->publishSourceMaterial(asset);
        auto* result = mesh.get();
        node->addMesh(std::move(mesh));
        require(scene.attach(std::move(node)), "cannot attach color target");
        return result;
    };
    auto* a = add("A");
    auto* b = add("B");
    ProjectDocument document(scene, assets, "color");
    const auto first = *MaterialTarget::capture(scene, *a, MaterialScope::Instance);
    const auto second = *MaterialTarget::capture(scene, *b, MaterialScope::Instance);
    const auto shared = *MaterialTarget::capture(scene, *a, MaterialScope::Shared);
    auto& preview = document.materialPreview();
    auto& history = document.history();
    const auto clean = [&] {
        return !a->hasMaterialOverrides() && !b->hasMaterialOverrides() && !history.canUndo() && history.canRedo() &&
            asset->material.diffuseColor == white && !document.hasUnsavedChanges();
    };
    require(preview.update({first, second}, "baseColor", red) && !history.canUndo() &&
        preview.update({first, second}, "baseColor", green) && preview.finish(true) && history.undo(scene) && clean(),
        "color preview was not one command");
    require(preview.update({first}, "baseColor", red) && history.canRedo() &&
        preview.update({first}, "baseColor", white) && preview.finish(true) && clean(), "no-op created a local override");
    require(preview.update({shared}, "baseColor", red) && b->resolvedMaterial().diffuseColor == red &&
        preview.finish(false) && clean(), "shared cancel left color or truncated redo");
    require(!preview.update({first, first}, "baseColor", red) && !preview.update({shared, second}, "baseColor", red) &&
        !preview.update({first, second}, "baseColor", glm::vec3(-1)) && clean(), "invalid color batch published");
    require(preview.update({first, second}, "baseColor", red) && !preview.update({first}, "baseColor", green) &&
        clean(), "changed batch membership leaked a preview");
    require(a->setMaterialOverride("baseColor", green) && preview.update({first, second}, "baseColor", red) &&
        preview.update({first, second}, "baseColor", white) && preview.finish(true) &&
        a->resolvedMaterial().diffuseColor == green && !b->hasMaterialOverrides() && history.canRedo() &&
        !document.hasUnsavedChanges(), "return to primary color flattened mixed values");
    a->resetMaterialInstance();
    require(preview.update({first, second}, "baseColor", red), "hidden member setup failed");
    scene.findNode(first.nodeId())->setVisible(false);
    require(!preview.finish(true) && clean(), "hidden member accepted batch");
    scene.findNode(first.nodeId())->setVisible(true);
    {
        ProjectDocument closing(scene, assets, "closing");
        require(closing.materialPreview().update({shared}, "baseColor", red), "closing setup failed");
    }
    require(clean(), "closing document left a shared preview");
    // 模拟外部通过可写引用修改。取消只移除预览字段，提交也不能抢占冲突值。
    const auto unchangedHistory = [&] {
        return !history.canUndo() && history.canRedo() && history.atSavePoint() && !document.hasUnsavedChanges();
    };
    require(preview.update({first, second}, "baseColor", red) &&
        b->ensureMaterialInstance().overrides.set("roughness", .37f), "external roughness setup failed");
    const bool cancelled = preview.finish(false);
    const bool keptRoughness = !a->hasMaterialOverrides() && b->materialInstance() && b->resolvedMaterial().roughness == .37f &&
        !b->materialInstance()->overrides.find("baseColor") && unchangedHistory();
    b->resetMaterialInstance();
    require(preview.update({first, second}, "baseColor", red) &&
        b->ensureMaterialInstance().overrides.set("baseColor", green), "conflicting color setup failed");
    const bool committed = preview.finish(true);
    const bool keptColor = !a->hasMaterialOverrides() && b->resolvedMaterial().diffuseColor == green && unchangedHistory();
    a->resetMaterialInstance();
    b->resetMaterialInstance();
    require(preview.update({first, second}, "baseColor", red), "same-instance rebind setup failed");
    b->publishMaterialBinding(asset, b->materialInstance());
    const bool rebound = preview.finish(true);
    std::cout << "External edits: cancelled=" << cancelled << " keptRoughness=" << keptRoughness
        << " committed=" << committed << " keptColor=" << keptColor << " rebound=" << rebound
        << " leftover=" << b->hasMaterialOverrides() << '\n';
    require(cancelled && keptRoughness && !committed && keptColor && !rebound && clean(), "preview rollback lost external edits");
    require(preview.update({first, second}, "baseColor", red), "replacement setup failed");
    auto replacement = std::make_shared<MaterialInstance>(asset);
    require(replacement->overrides.set("baseColor", red), "replacement color setup failed");
    b->publishMaterialBinding(asset, replacement);
    require(!preview.finish(true) && !a->hasMaterialOverrides() && b->materialInstance() == replacement &&
        b->resolvedMaterial().diffuseColor == red && unchangedHistory(), "replacement mistaken for preview");
    b->resetMaterialInstance();
    require(preview.update({first, second}, "baseColor", red), "stale slot setup failed");
    b->publishMaterialBinding(std::make_shared<MaterialAsset>(), {});
    require(!preview.finish(true) && clean(), "stale slot did not roll back the rest");
    require(preview.update({shared}, "baseColor", green), "shared setup failed");
    auto detached = scene.detach(scene.findNode(first.nodeId()));
    require(detached && !preview.finish(true) && clean(), "orphaned shared preview changed the asset");
    std::cout << "Color preview: shared and local cancel, no-op, stale slot and orphan rollback preserved redo\n";
}

void checkTransformHistory(AssetManager& assets) {
    Scene scene("Transform history");
    const auto add = [&](const char* name, SceneNode* parent = nullptr) {
        auto node = std::make_unique<SceneNode>(name);
        auto* result = node.get();
        require(scene.attach(std::move(node), parent), "could not attach transform fixture");
        return result;
    };
    auto* group = add("Group");
    auto* child = add("Child", group);
    auto* lamp = add("Lamp");
    auto* mist = add("Mist");
    lamp->setLight(SceneLight{});
    mist->setFogMedium(FogMedium{});
    group->getTransform().setLocalPosition({4, 2, 0});
    group->getTransform().setLocalRotation({0, 0, 90});
    child->getTransform().SetSourceLocalMatrix(glm::translate(glm::mat4(1), glm::vec3(2, 0, 0)));
    ProjectDocument document(scene, assets, "transform");
    auto& edits = document.transforms();
    auto& history = document.history();
    const auto pos = [&](SceneNode* node) {
        scene.updateWorldTransforms();
        return glm::vec3(node->getTransform().worldMatrix()[3]);
    };
    const auto close = [](glm::vec3 a, glm::vec3 b) { return glm::distance(a, b) < .0001f; };
    const auto a = group->getId(), b = child->getId(), c = lamp->getId(), d = mist->getId();
    const auto x = glm::vec3(1, 0, 0), y = glm::vec3(0, 1, 0), z = glm::vec3(0, 0, 1);
    const auto origin = pos(child);
    const auto basis = transformAxes(*child, TransformAxisSpace::Local);
    require(close(origin, {4, 4, 0}) && basis && close((*basis)[0], y), "parent or source matrix lost");
    const auto translate = [&](glm::vec3 axis, float amount, bool snap = false) {
        return edits.preview({TransformTool::Translate, {}, axis, amount, snap});
    };
    const auto path = std::filesystem::path("logs/material-regression/ordinary.renderproj");
    require(edits.begin({{a}, {b}, {c}, {d}}), "mixed gesture refused");
    for (int i = 1; i <= 40; ++i)
        require(translate(x, .019f * i, true) && !history.canUndo(), "preview became a command");
    require(close(pos(child), origin + .75f * x) && close(pos(lamp), .75f * x) && close(pos(mist), .75f * x) &&
        child->getTransform().localPosition() == glm::vec3(0) && !document.save(path) &&
        edits.finish(true) && document.hasUnstoredSceneEdits() && document.save(path) && history.atSavePoint(),
        "parent applied twice or ordinary save failed");
    require(history.undo(scene) && document.hasUnsavedChanges() && close(pos(child), origin) && !history.canUndo(),
        "mixed undo did not restore the child or dirty state");
    require(history.redo(scene) && !document.hasUnsavedChanges() && close(pos(child), origin + .75f * x),
        "mixed redo did not restore the saved transform");
    require(history.undo(scene), "could not undo the saved transform a second time");
    if (!document.save(path)) throw std::runtime_error("save after mixed undo: " + document.status());
    require(history.canRedo(), "saving the undone transform truncated redo");
    require(edits.begin({{b}}) && translate((*basis)[0], 1.f) && close(pos(child), origin + y) &&
        edits.finish(false) && close(pos(child), origin) && history.canRedo(), "local drag did not cancel");
    require(edits.begin({{b}}) && translate(x, 0.f) && edits.finish(true) && history.atSavePoint() && history.canRedo(),
        "zero change truncated redo");
    for (bool hide : {false, true}) {
        require(edits.begin({{c}, {b}}) && translate(x, 2.f), "final validation preview failed");
        if (hide) group->setVisible(false);
        else group->getTransform().setLocalScale({0, 1, 1});
        const bool committed = edits.finish(true);
        std::cout << "Parent " << (hide ? "hidden" : "singular") << " at finish: committed=" << committed << '\n';
        require(!committed && !document.hasUnsavedChanges() && history.canRedo() &&
            pos(lamp) == glm::vec3(0) && child->getTransform().localPosition() == glm::vec3(0) &&
            (hide ? !group->isVisibleSelf() : group->getTransform().localScale().x == 0.f),
            "finish used an invalid parent or overwrote an external edit");
        group->setVisible(true);
        group->getTransform().setLocalScale({1, 1, 1});
    }
    const auto light = LightingState::capture(*lamp);
    require(edits.begin({{c}, {b}}) && translate(x, 2.f), "interlock preview failed");
    auto temporary = LightingState::capture(*lamp);
    auto brighter = temporary;
    brighter.light->intensity += 1.f;
    const bool removed = document.lighting().remove(c);
    std::cout << "Remove light during preview=" << removed << '\n';
    require(!removed && !document.lighting().add(light) && !document.lighting().preview(c, brighter) &&
        !document.lighting().edit(c, temporary, brighter) && !history.redo(scene) &&
        edits.finish(false) && !history.canUndo() && history.canRedo() && !document.hasUnsavedChanges() &&
        pos(lamp) == glm::vec3(0) && close(pos(child), origin), "lighting command captured temporary values");
    require(document.lighting().remove(c) && !scene.findNode(c) && history.undo(scene) &&
        scene.findNode(c) == lamp && pos(lamp) == glm::vec3(0) && history.atSavePoint(), "normal light undo failed");
    require(document.lighting().preview(c, brighter) && !edits.begin({{b}}) && !history.redo(scene) &&
        document.lighting().finishPreview(false) && history.canRedo() && pos(lamp) == glm::vec3(0),
        "lighting preview allowed overlapping edits");
    require(edits.begin({{c}, {b}}) && translate(x, 2.f), "hidden test preview failed");
    child->setVisible(false);
    require(!translate(x, 3.f) && !child->isVisibleSelf() && close(pos(child), origin) &&
        pos(lamp) == glm::vec3(0) && history.canRedo(), "external visibility edit was lost or preview leaked");
    child->setVisible(true);
    group->getTransform().setLocalScale({2, 1, 1});
    require(edits.begin({{c}, {b}}) && translate(y, .25f) &&
        !edits.preview({TransformTool::Rotate, {}, z, 45, false}) && !edits.active() &&
        pos(lamp) == glm::vec3(0) && child->getTransform().localPosition() == glm::vec3(0) &&
        !document.hasUnsavedChanges() && history.canRedo(), "shear left a partial edit");
    group->getTransform().setLocalScale({0, 1, 1});
    require(edits.begin({{c}, {b}}) && !translate(x, 1) && pos(lamp) == glm::vec3(0) && history.canRedo(),
        "singular parent allowed a partial edit");
    group->getTransform().setLocalScale({1, 1, 1});
    require(edits.begin({{c}, {b}}) && translate(x, 2) && scene.reparent(child, nullptr) &&
        !edits.finish(true) && pos(lamp) == glm::vec3(0) && child->getTransform().localPosition() == glm::vec3(0) &&
        history.canRedo() && scene.reparent(child, group), "stale target left a partial edit");
    // 绕自身世界原点旋转，导入偏移不可改变轴心；随后按世界 X 放大，验证角度和倍率吸附。
    require(edits.begin({{b}}) && edits.preview({TransformTool::Rotate, origin, z, 83.f, true}) &&
        edits.finish(true) && close(pos(child), origin) && close(child->getTransform().localRotation(), 90.f * z) &&
        history.undo(scene), "snapped world rotation lost pivot");
    require(edits.begin({{b}}) && edits.preview({TransformTool::Scale, origin, x, 1.24f, true}) &&
        edits.finish(true) && close(pos(child), origin) && close(child->getTransform().localScale(), {1, 1.2f, 1}) &&
        history.undo(scene), "world scale did not map into the rotated parent");
    require(edits.begin({{c}, {d}}) && translate(x, 1.f) && edits.finish(true) &&
        !document.hasUnstoredSceneEdits() && document.save(path) && history.undo(scene) && history.redo(scene) &&
        !document.hasUnsavedChanges(), "managed lights/fog cannot be saved");
    std::cout << "Transforms: 40 updates, mixed parent+child+lamp+mist x=0.75 once, shear/singular/stale rolled back, light/fog saved\n";
}

}
