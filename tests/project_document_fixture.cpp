#include "project_document_fixture.h"

#include <Application/ProjectAnimation.h>
#include <Application/ProjectDocument.h>
#include <Application/WorkbenchSelection.h>
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Renderer/SceneExtraction.h>
#include "../src/Example/ViewerScene.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#ifdef _WIN32
#include <share.h>
#endif

namespace project_document_tests {
using namespace realtimerenderingengine;

static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

static void checkHierarchy(AssetManager& assets, const std::filesystem::path& folder) {
    using Keep = ProjectDocument::Keep;
    Scene scene("Hierarchy");
    const auto add = [&](const char* name, SceneNode* parent = nullptr) {
        auto node = std::make_unique<SceneNode>(name);
        auto* result = node.get();
        require(scene.attach(std::move(node), parent), "cannot attach hierarchy fixture");
        return result;
    };
    auto* spare = add("Spare");
    auto* left = add("Left");
    auto* right = add("Right");
    auto* a = add("A", left);
    auto* b = add("B", left);
    add("C", right);
    const auto source = glm::translate(glm::mat4(1), glm::vec3(3, 0, 0));
    a->getTransform().SetSourceLocalMatrix(source);
    a->getTransform().setLocalPosition({2, 0, 0});
    left->getTransform().setLocalPosition({10, 0, 0});
    right->getTransform().setLocalPosition({-4, 0, 0});
    ProjectDocument document(scene, assets, "tree");
    auto& history = document.history();
    const auto old = scene.hierarchy();
    const auto id = a->getId(), target = right->getId();
    const auto x = [&] {
        scene.updateWorldTransforms();
        return a->getTransform().worldMatrix()[3].x;
    };
    // 左侧 10 + 2 + 3 = 15，换到右侧为 -4 + 16 + 3。只保留局部值则为 -4 + 2 + 3。
    const auto path = folder / "hierarchy.renderproj";
    require(x() == 15 && document.reparent({id, b->getId()}, target, Keep::World) && x() == 15 &&
        a->getTransform().localPosition().x == 16 && a->getTransform().GetSourceLocalMatrix() == source &&
        right->getChildren().size() == 3 && right->getChildren().at(1).get() == a &&
        document.save(path) && history.undo(scene) && scene.hierarchy() == old && x() == 15 &&
        history.redo(scene) && history.atSavePoint() && !document.hasUnsavedChanges(), "world reparent or undo failed");
    const auto saved = scene.hierarchy();
    require(!document.reparent({target}, id, Keep::Local) && !document.reparent({id, 0}, target, Keep::World) &&
        !document.reparent({id}, id, Keep::Local) && !document.reparent({id}, ~target, Keep::World) &&
        history.atSavePoint() && scene.hierarchy() == saved, "bad target moved the group");
    require(history.undo(scene) && document.reparent({id}, target, Keep::Local) && x() == 1 &&
        a->getTransform().localPosition().x == 2 && !history.canRedo() && document.open(path) &&
        scene.hierarchy() == saved && x() == 15 && !history.canUndo(), "local reparent or hierarchy reload failed");

    // 新父旋转 45 度，旧父缩放 X 两倍。组内第一项可表示，第二项含剪切，必须整组拒绝。
    right->getTransform().setLocalScale({2, 1, 1});
    left->getTransform().setLocalRotation({0, 0, 45});
    const auto before = NodeTransform(*b);
    const auto untouched = NodeTransform(*spare);
    require(!document.reparent({spare->getId(), b->getId()}, left->getId(), Keep::World) &&
        NodeTransform(*b) == before && NodeTransform(*spare) == untouched && scene.hierarchy() == saved && history.atSavePoint() && !history.canUndo(),
        "sheared basis accepted");
    left->getTransform().setLocalScale({0, 1, 1});
    require(!document.reparent({id}, left->getId(), Keep::World) && scene.hierarchy() == saved &&
        history.atSavePoint(), "singular parent accepted");
    left->getTransform().setLocalRotation({0, 0, 0});
    left->getTransform().setLocalScale({-1, 1, 1});
    const auto world = x();
    require(document.reparent({id}, left->getId(), Keep::World) && x() == world &&
        a->getTransform().localScale().x == -2 && history.undo(scene), "reflection lost");
    // 来源矩阵可以不可逆，保持世界只要求父矩阵可逆。
    b->getTransform().SetSourceLocalMatrix(glm::scale(glm::mat4(1), glm::vec3(0, 1, 1)));
    require(keepWorldTransform(*b, glm::mat4(1)).has_value(), "inverted source matrix during reparent");
    auto broken = saved;
    broken.front().parent = broken.front().node;
    require(!scene.setHierarchy(broken) && scene.hierarchy() == saved, "cycle accepted");
    broken.front() = broken.back();
    require(!scene.setHierarchy(broken) && scene.hierarchy() == saved, "duplicate identity accepted");
    std::cout << "Hierarchy: world=15 edit=16 local=1, mirror, sibling order, undo, cycle/shear/singular rejected\n";
}

namespace fs = std::filesystem;

// 每套用例使用独立的工作目录。同一文档中的保存、迁移和重开共享文件，重新构建场景及资产管理器。
class ProjectCases {
public:
    explicit ProjectCases(RenderContext& device) : context(device) {}

    void run() {
        fs::create_directories(moved);
        verifySceneSections();
        verifyLightingHistory();
        verifyEmitterAppearance();
        verifyFixedProject();
        verifyPresetSlots();
        verifyRelocation();
    }

private:
    RenderContext& context;
    const fs::path folder = fs::path("logs/material-regression") / newPersistentId();
    const fs::path moved = folder / "moved";

    static std::string read(const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }

    void verifySceneSections() {
        AssetManager assets(context, ".");
        checkHierarchy(assets, folder);
        verifyEffects(assets);
        verifyViewpoints(assets);
        verifyInterleavedImports(assets);
        verifyGroups(assets);
        verifyLocalTransforms(assets);
    }

    void verifyEffects(AssetManager& assets) {
        Scene scene("Effects");
        RenderFrameOptions options;
        ProjectDocument doc(scene, assets, "effects");
        auto& effects = doc.effects();
        auto& history = doc.history();
        effects.bind(options);
        LightingState fog;
        fog.fog.emplace();
        const auto id = doc.lighting().add(fog);
        require(id && options.froxelFog.enabled && options.froxelFog.localLighting.enabled &&
            options.analyticFog.extinction == 0 && history.undo(scene) && !scene.findNode(id) &&
            !options.froxelFog.enabled && options.analyticFog.extinction == AnalyticFogOptions{}.extinction &&
            !doc.hasUnsavedChanges(), "fog switch was not part of add command");
        auto draft = options;
        draft.display.exposure = 2.f;
        require(effects.edit(draft, true) && options.display.exposure == 2.f && history.canRedo() &&
            !doc.save(folder / "effects.renderproj") && effects.finish(false) && !doc.hasUnsavedChanges() &&
            options.display.exposure == DisplayOptions{}.exposure && history.redo(scene) &&
            scene.findNode(id) && options.froxelFog.enabled, "effect preview ate redo or lost the fog");
        draft = options;
        draft.clearColor = {.25f, .5f, .1f, 1.f};
        draft.froxelFog.enabled = false;
        draft.froxelFog.tileSize = 12;
        draft.froxelFog.localLighting.depthSamples = 6;
        draft.display.exposure = 1.75f;
        draft.display.grade.enabled = true;
        draft.display.grade.highlights = {.1f, .2f, .3f};
        draft.display.autoExposure.enabled = true;
        draft.display.toneCurve = ToneCurve::Filmic;
        draft.display.lens.enabled = true;
        draft.display.lens.zoom = 1.25f;
        draft.depthOfField.enabled = true;
        draft.screenSpaceAo.algorithm = ScreenSpaceAoAlgorithm::Gtao;
        draft.screenSpaceReflection.enabled = true;
        draft.effect = PostProcessEffect::RadialBlur;
        draft.radialBlur.pixelFilter.samples = RadialSampleCount::Sixteen;
        draft.bloom.enabled = false;
        draft.pixelRipple.radiusPx = 127.f;
        draft.shutterBlur.samples = 11;
        VolumeProfile zone;
        zone.name = "同名区域";
        zone.global = false;
        zone.center = {3, 2, 1};
        zone.tone.mode = VolumeOverride::Bypass;
        draft.volumeProfiles.push_back(zone);
        zone.tone.mode = VolumeOverride::Blend;
        zone.weight = .4f;
        draft.volumeProfiles.push_back(zone);
        require(effects.edit(draft, true), "effects draft was not displayed");
        draft.display.exposure = 2.25f;
        const auto file = folder / "effects.renderproj";
        require(effects.edit(draft, true) && effects.finish(true) && doc.save(file) && history.undo(scene) &&
            options.volumeProfiles.empty() && options.froxelFog.enabled && history.redo(scene) &&
            !doc.hasUnsavedChanges() && options.display.exposure == 2.25f, "effect drag was not atomic");
        const auto bytes = read(file);
        draft.volumeProfiles.front().weight = 1.1f;
        require(!effects.edit(draft) && !doc.hasUnsavedChanges(), "bad volume accepted");
        const auto reject = [&](std::string field, std::string value) {
            auto bad = bytes;
            const auto start = bad.find(field, bad.find("effects 2 "));
            require(start != std::string::npos, "missing effect field");
            bad.replace(start, field.size(), value);
            std::ofstream(folder / "bad-effect.renderproj", std::ios::binary) << bad;
            require(!doc.open(folder / "bad-effect.renderproj") && history.canUndo() && history.atSavePoint() &&
                options.volumeProfiles.size() == 2 && read(file) == bytes, "bad effect overwrote the live project");
        };
        reject("effects 2 ", "effects 1 ");
        reject("grid 12", "grid 0");
        reject("post 1", "post 77");
        reject("post 1 0", "post 1 -1");
        reject("profiles ", "profiles 99999999");
        reject("tone 0", "tone 42");
        reject("exposure 0 2.25", "exposure 0 nan");
        Scene fresh("Effects");
        RenderFrameOptions live;
        live.renderScale = .67f;
        live.froxelFog.enabled = true;
        live.froxelFog.measureGpu = true;
        live.depthOfField.exportCircleOfConfusion = true;
        live.time = 73.f;
        live.pixelRipple.startTimeSeconds = 29.f;
        ProjectDocument reopened(fresh, assets, "effects");
        require(reopened.open(file), "effect project did not reopen");
        reopened.effects().bind(live);
        require(live.clearColor == draft.clearColor && !live.froxelFog.enabled && live.froxelFog.tileSize == 12 &&
            live.froxelFog.localLighting.depthSamples == 6 && live.display.exposure == 2.25f &&
            live.display.lens.zoom == 1.25f && live.display.grade.highlights == draft.display.grade.highlights &&
            live.effect == draft.effect && live.shutterBlur.samples == 11 && live.bloom.enabled == false &&
            live.volumeProfiles.size() == 2 && live.volumeProfiles[0].name == zone.name &&
            live.volumeProfiles[0].tone.mode == VolumeOverride::Bypass && live.volumeProfiles[1].weight == .4f &&
            live.renderScale == .67f && live.froxelFog.measureGpu && live.depthOfField.exportCircleOfConfusion &&
            live.time == 73.f && live.pixelRipple.startTimeSeconds == 29.f && reopened.save(file) && read(file) == bytes,
            "effects or host settings did not survive project load");
        // 场景风格独立于材质，可撤销，坏文件不能污染当前视图。
        require(live.sceneStyle.mode == SceneStyle::Material, "default scene style changed on load");
        auto styled = options;
        styled.sceneStyle = {SceneStyle::Illustrated, .8f, .04f, {.45f, .6f, .92f}};
        const auto styleFile = folder / "styled.renderproj";
        require(effects.edit(styled) && options.sceneStyle.mode == SceneStyle::Illustrated &&
            history.undo(scene) && options.sceneStyle.mode == SceneStyle::Material &&
            history.redo(scene) && doc.save(styleFile), "style edit lost undo or redo");
        auto styleText = read(styleFile);
        const auto startStyle = styleText.find("style 1 ");
        require(startStyle != std::string::npos && reopened.open(styleFile) &&
            live.sceneStyle.mode == SceneStyle::Illustrated && live.sceneStyle.strength == .8f &&
            live.sceneStyle.softness == .04f && live.sceneStyle.shadowTint == styled.sceneStyle.shadowTint &&
            reopened.save(styleFile) && read(styleFile) == styleText, "lighting style did not round trip");
        styleText.replace(startStyle, 8, "style 2 ");
        std::ofstream(folder / "bad-style.renderproj", std::ios::binary) << styleText;
        require(!reopened.open(folder / "bad-style.renderproj") && live.sceneStyle.mode == SceneStyle::Illustrated &&
            reopened.open(file) && live.sceneStyle.mode == SceneStyle::Material, "invalid or stale style leaked");
        std::cout << "Effects: 2 ordered volumes, fog off, host diagnostics retained, exact round trip\n";
    }

    void verifyViewpoints(AssetManager& assets) {
        Scene scene("Viewpoints");
        Camera camera({1, 2, 3});
        ProjectDocument doc(scene, assets, "views");
        auto& views = doc.cameras();
        views.bind(camera);
        const auto initial = views.active();
        const auto identity = camera.getView(1.f).cameraId;
        const auto path = folder / "views.renderproj";
        auto& history = doc.history();
        camera.setPosition({4, 5, 6});
        camera.setOrientation(27, -22);
        camera.setVerticalFov(62);
        require(!doc.hasUnsavedChanges() && views.add() && views.active() != initial && doc.hasUnsavedChanges(),
            "camera capture did not edit the document");
        const auto other = views.active();
        camera.setPosition({7, 8, 9});
        require(views.update() && views.select(initial) && camera.position() == glm::vec3(1, 2, 3) &&
            history.undo(scene) && views.active() == other && camera.position() == glm::vec3(7, 8, 9) &&
            camera.getView(1.f).cameraId == identity && history.redo(scene) && doc.save(path),
            "camera switching or history lost the pose or runtime identity");
        require(views.select(other) && history.undo(scene) && !views.select("stale") && history.canRedo() &&
            !doc.hasUnsavedChanges(), "stale camera edit consumed redo");
        // 当前自由取景可不同于保存的机位，手动保存项目时两者都要保留。
        camera.setPosition({11, 12, 13});
        require(doc.save(path) && history.canRedo(), "free view did not save");
        const auto bytes = read(path);
        const auto corrupt = [&](std::string key, std::string value) {
            auto bad = bytes;
            const auto start = bad.find(key, bad.find("cameras 1 "));
            require(start != std::string::npos, "missing camera field");
            bad.replace(start, key.size(), value);
            std::ofstream(folder / "bad-camera.renderproj", std::ios::binary) << bad;
            require(!doc.open(folder / "bad-camera.renderproj") && history.canRedo() && history.atSavePoint() &&
                camera.position() == glm::vec3(11, 12, 13) && views.active() == initial && read(path) == bytes,
                "damaged camera replaced live data");
        };
        corrupt(initial, newPersistentId());
        corrupt(other, initial);
        corrupt(" 11 12 13 ", " nan 12 13 ");
        corrupt(" 27 -22 62", " 27 -22 180");
        Scene fresh("Views");
        Camera second;
        ProjectDocument restored(fresh, assets, "views");
        require(restored.open(path), "camera project did not open");
        restored.cameras().bind(second);
        require(restored.cameras().active() == initial && second.position() == camera.position() &&
            !restored.hasUnsavedChanges() && restored.cameras().select(other) &&
            second.position() == glm::vec3(7, 8, 9) && second.yaw() == 27 && second.pitch() == -22 &&
            second.verticalFov() == 62 && restored.history().undo(fresh) && !restored.hasUnsavedChanges() &&
            restored.save(path) && read(path) == bytes, "active, live or named view lost on reopen");
        std::cout << "Cameras: active and live distinct, switch, undo, redo, FOV and duplicate ID guards passed\n";
    }

    void verifyInterleavedImports(AssetManager& assets) {
        Scene ordered("Interleaved imports");
        auto a = std::make_unique<SceneNode>("A"), b = std::make_unique<SceneNode>("B");
        auto lamp = std::make_unique<SceneNode>("L");
        lamp->setLight(SceneLight{});
        const auto parent = a->getId(), child = b->getId(), light = lamp->getId();
        require(ordered.attach(std::move(a)) && ordered.attach(std::move(b)) && ordered.attach(std::move(lamp)),
            "cannot create interleaved roots");
        ProjectDocument doc(ordered, assets, "ordering");
        auto& history = doc.history();
        const auto model = assets.loadModelAsset("tests/fixtures/uv_sampler.gltf");
        const auto file = folder / "order.renderproj";
        require(model && doc.reparent({child}, parent, ProjectDocument::Keep::Local) &&
            doc.lighting().remove(light) && doc.attachModel(*model) && history.undo(ordered) && doc.save(file),
            "cannot prepare late import");
        const auto saved = ordered.hierarchy();
        const auto bytes = read(file);
        require(history.undo(ordered) && history.redo(ordered) && history.atSavePoint() &&
            ordered.hierarchy() == saved && doc.save(file) && read(file) == bytes &&
            history.redo(ordered) && !ordered.findNode(light), "late import moved past the saved light");
        require(history.undo(ordered) && ordered.getRootChildren().at(1)->getId() == light,
            "restored tail crossed the new root");
        // 末尾模型撤销期间又收到一个异步根。重做必须回到原位置，并允许下一条结构命令继续重做。
        auto drag = AssetDrag::capture(ordered, *ordered.getMeshNodes().front()->getMeshes().front(), AssetKind::Model, nullptr);
        require(bool(drag), "cannot capture model for replay");
        const auto dropped = doc.dropAsset(*drag, nullptr).root;
        require(dropped && doc.reparent({child}, dropped, ProjectDocument::Keep::Local) &&
            history.undo(ordered) && history.undo(ordered) && doc.attachModel(*model) && history.redo(ordered) &&
            ordered.getRootChildren().at(3)->getId() == dropped && history.redo(ordered) &&
            ordered.findNode(child)->getParent() == ordered.findNode(dropped), "late import reordered redone model");
        std::cout << "Late roots: lamp and model retain insertion position, save is byte-identical, redo chain valid\n";
    }

    void verifyGroups(AssetManager& assets) {
        Scene objects("Groups");
        ProjectDocument doc(objects, assets, "groups");
        auto& history = doc.history();
        const auto file = folder / "groups.renderproj";
        const auto group = doc.createGroup("Pair A");
        auto model = assets.loadModelAsset("tests/fixtures/uv_sampler.gltf");
        require(group && model && !doc.createGroup("") && !doc.createGroup("bad\nname"),
            "group creation or validation failed");
        const auto first = doc.addModel(*model);
        require(first && history.undo(objects) && !objects.findNode(first) &&
            history.redo(objects) && objects.findNode(first) &&
            doc.reparent({first}, group, ProjectDocument::Keep::Local), "model creation missing from history");
        auto& original = *objects.getMeshNodes().front()->getMeshes().front();
        const auto target = MaterialTarget::capture(objects, original, MaterialScope::Instance).value();
        require(editMaterial(history, objects, target, {{"roughness", .25f}}), "copy material setup failed");
        const auto copy = doc.duplicateObject(group);
        require(copy && copy != group && objects.getMeshNodes().size() == 2, "copy of group failed");
        auto* root = objects.findNode(copy);
        const auto second = root->getChildren().front()->getId();
        auto& local = *objects.getMeshNodes().back()->getMeshes().front();
        require(second != first && original.geometryAsset() == local.geometryAsset() &&
            original.effectiveMaterialAsset() == local.effectiveMaterialAsset() &&
            original.materialInstance() != local.materialInstance() && local.resolvedMaterial().roughness == .25f &&
            editMaterial(history, objects, MaterialTarget::capture(objects, local, MaterialScope::Instance).value(),
                {{"roughness", .75f}}) && original.resolvedMaterial().roughness == .25f && doc.save(file),
            "group copy shared an instance override or failed to save");
        const auto saved = read(file);
        const auto order = objects.hierarchy();
        const auto drag = AssetDrag::capture(objects, local, AssetKind::Model, nullptr).value();
        require(doc.removeObject(copy) && !objects.findNode(second) && !doc.removeObject(copy) &&
            history.undo(objects) && objects.findNode(copy) == root && objects.hierarchy() == order &&
            doc.dropAsset(drag, nullptr).result == AssetDropResult::Expired && !doc.hasUnsavedChanges() &&
            doc.save(file) && read(file) == saved && history.canRedo(), "deletion lost identity, ordering or save point");
        AssetManager fresh(context, ".");
        Scene reopened("Groups");
        ProjectDocument other(reopened, fresh, "groups");
        require(other.open(file) && reopened.getRootChildren().size() == 2 && reopened.getMeshNodes().size() == 2 &&
            reopened.getMeshNodes().front()->getMeshes().front()->resolvedMaterial().roughness == .25f &&
            reopened.getMeshNodes().back()->getMeshes().front()->resolvedMaterial().roughness == .75f &&
            other.save(file) && read(file) == saved, "cold group reload changed identity or edits");
        require(history.redo(objects) && !objects.findNode(second) && doc.save(file) && !doc.hasUnsavedChanges(),
            "group removal not saved");
        Scene trimmed("Groups");
        ProjectDocument deleted(trimmed, fresh, "groups");
        require(deleted.open(file) && trimmed.getRootChildren().size() == 1 &&
            trimmed.getMeshNodes().size() == 1 && !deleted.history().canUndo(), "deleted group came back");
        require(history.undo(objects) && doc.removeObject(first) && history.undo(objects) &&
            objects.hierarchy() == order && !doc.duplicateObject(0) && !doc.removeObject(0),
            "nested deletion or stale command changed order");
        std::cout << "Groups: stable IDs after undo, shared source, independent overrides, cold deletion persisted\n";
    }

    void verifyLocalTransforms(AssetManager& assets) {
        // 导入矩阵在编辑层右侧。直接保存采样后的局部矩阵会重复平移或丢掉镜像。
        Scene scene("Local transforms");
        ProjectDocument project(scene, assets, "ordinary");
        const auto model = assets.loadModelAsset("tests/fixtures/uv_sampler.gltf");
        require(model && project.attachModel(*model) && project.attachModel(*model), "cannot prepare model pair");
        const auto file = folder / "pair.renderproj";
        auto* first = scene.getMeshNodes().front();
        auto* second = scene.getMeshNodes().back();
        const auto sourceMatrix = first->getTransform().GetSourceLocalMatrix();
        NodeTransform expected(*first);
        expected.position = {2.f, -3.f, 4.f};
        expected.rotation = {11.f, 22.f, 33.f};
        expected.scale = {-2.f, 3.f, .5f};
        auto& edits = project.transforms();
        auto& history = project.history();
        const SelectionItem target{first->getId()};
        require(edits.begin({target}) && edits.previewLocal(target, expected) && edits.finish(true) &&
            edits.setVisible(*second, false) && project.save(file) && !project.hasUnsavedChanges(),
            "ordinary TRS and visibility did not save");
        const auto bytes = read(file);
        require(history.undo(scene) && second->isVisibleSelf() && project.hasUnsavedChanges() &&
            history.redo(scene) && !project.hasUnsavedChanges(), "ordinary save point lost");
        Scene restored("Pair");
        AssetManager fresh(context, ".");
        ProjectDocument opened(restored, fresh, "ordinary");
        require(opened.open(file) && restored.getRootChildren().size() == 2 && !opened.hasUnsavedChanges(),
            "ordinary saved pair did not reopen");
        auto* a = restored.getMeshNodes().front();
        auto* b = restored.getMeshNodes().back();
        require(a->getTransform().GetSourceLocalMatrix() == sourceMatrix && NodeTransform(*a) == expected &&
            !b->isVisibleSelf() && b->getTransform().localPosition() == glm::vec3(0) &&
            a->getMeshes().front()->source == b->getMeshes().front()->source,
            "model slots, source matrix or independent edits lost");
        require(history.undo(scene), "cannot stage failed read");
        const auto reject = [&](const std::string& bad) {
            const auto invalid = folder / "invalid-nodes.renderproj";
            std::ofstream(invalid, std::ios::binary) << bad;
            require(!project.open(invalid) && second->isVisibleSelf() && NodeTransform(*first) == expected &&
                history.canRedo() && project.hasUnsavedChanges() && read(file) == bytes,
                "invalid node data polluted the live project");
        };
        const auto field = bytes.find(" 2 -3 4 11 22 33 -2 3 0.5");
        require(field != std::string::npos, "missing editable TRS fields");
        reject(std::string(bytes).replace(field, 2, " nan"));
        reject(std::string(bytes).replace(field, 2, " inf"));
        reject(bytes.substr(0, field));
        const auto key = bytes.find("node \"");
        require(key != std::string::npos, "missing node binding");
        reject(std::string(bytes).replace(key + 6, 1, "!"));
        const auto next = bytes.find("node \"", key + 6);
        require(next != std::string::npos, "pair missing second key");
        reject(std::string(bytes).replace(next + 6, 41, bytes.substr(key + 6, 41)));
        const auto source = bytes.find(" 1 0 0 0 ", field);
        require(source != std::string::npos, "source matrix missing");
        reject(std::string(bytes).replace(source, 2, " 2"));
        // 非法来源节点必须在发布前拒绝，不能让登记异常逃到宿主主循环。
        auto invalid = std::make_shared<ModelAsset>(*model);
        invalid->root = std::make_shared<ModelNodeAsset>(*model->root);
        auto child = std::make_shared<ModelNodeAsset>();
        invalid->root->children.push_back(child);
        for (const auto& name : {std::string("A\nB"), std::string(65536, 'x')}) {
            child->name = name;
            require(!project.attachModel(*invalid) && scene.getRootChildren().size() == 2 &&
                history.canRedo() && project.hasUnsavedChanges() && read(file) == bytes,
                "malformed model registration changed live state");
        }
        require(history.redo(scene) && !project.hasUnsavedChanges(), "failed read consumed redo");
        require(!project.attachModel(*invalid) && history.atSavePoint() && !project.hasUnsavedChanges() &&
            edits.setVisible(*second, true) && history.undo(scene) && history.atSavePoint(),
            "rejected registration lost save point or prevented editing");
        // 模型根之间建立父子关系，来源仍各有一份独立的槽寻址表。
        const auto nested = moved / "nested.renderproj";
        const auto parent = scene.getRootChildren().front()->getId();
        const auto childId = scene.getRootChildren().back()->getId();
        require(project.reparent({childId}, parent, ProjectDocument::Keep::Local) && project.save(nested),
            "nested model save failed");
        Scene tree("Nested pair");
        ProjectDocument nestedProject(tree, fresh, "ordinary");
        require(nestedProject.open(nested) && tree.getRootChildren().size() == 1 && tree.getMeshNodes().size() == 2 &&
            NodeTransform(*tree.getMeshNodes().front()) == expected && !tree.getMeshNodes().back()->isVisibleSelf() &&
            tree.getMeshNodes().front()->getMeshes().front()->source == tree.getMeshNodes().back()->getMeshes().front()->source,
            "nested models lost shared geometry or edits");
        auto badTree = read(nested);
        const auto rootKey = badTree.find("link \"");
        const auto rootParent = badTree.find("\"root\"", rootKey);
        require(rootKey != std::string::npos && rootParent != std::string::npos, "missing hierarchy");
        badTree.replace(rootParent, 6, badTree.substr(rootKey + 5, rootParent - rootKey - 6));
        const auto corrupt = moved / "cycle.renderproj";
        std::ofstream(corrupt, std::ios::binary) << badTree;
        require(!project.open(corrupt) && history.atSavePoint() && history.canUndo() &&
            scene.findNode(childId)->getParent() == scene.findNode(parent), "corrupt hierarchy damaged live state");
        std::cout << "Ordinary scene: mirrored TRS, hidden sibling, shared source, cold open, corrupt rollback "
            "and malformed model names rejected before attach\n";
    }

    void verifyLightingHistory() {
        AssetManager assets(context, ".");
        const auto preset = [](Scene& scene) {
            auto& lamp = scene.addSpotLight({1, 2, 3}, {0, -1, 0}, glm::vec3(1.f), 7.f);
            lamp.getLight()->innerAngle = 12.f;
            lamp.getLight()->outerAngle = 31.f;
            return &lamp;
        };
        Scene scene("lighting");
        auto* lamp = preset(scene);
        const auto id = lamp->getId();
        ProjectDocument document(scene, assets, "lighting");
        auto& objects = document.lighting();
        auto& history = document.history();
        const auto initial = LightingState::capture(*lamp);
        auto edited = initial;
        edited.position = {.25f, 6.f, 3.f};
        edited.light->direction = {1, 0, -1};
        edited.light->intensity = 25.f;
        edited.light->attenuationModel = LocalLightAttenuationModel::InverseSquare;
        edited.light->innerAngle = 7.f;
        require(objects.edit(id, initial, edited) && document.hasUnsavedChanges() &&
            !objects.edit(id, initial, edited), "missing light edit or stale edit target accepted");
        auto drag = edited;
        drag.light->intensity += 1.f;
        require(history.undo(scene) && objects.preview(id, drag) && history.canRedo() &&
            document.hasUnsavedChanges() && !document.save(folder / "preview.renderproj") &&
            objects.finishPreview(false) && history.canRedo() && !document.hasUnsavedChanges() &&
            LightingState::capture(*lamp) == initial, "escape lost lighting state, save point or redo");
        require(objects.preview(id, drag) && objects.preview(id, edited) && objects.finishPreview(true) &&
            history.undo(scene) && LightingState::capture(*lamp) == initial && history.redo(scene),
            "multi-frame lighting drag did not become a single command");
        auto invalid = edited;
        invalid.light->innerAngle = 70.f;
        require(!objects.edit(id, edited, invalid) && history.undo(scene) && !document.hasUnsavedChanges() &&
            LightingState::capture(*lamp) == initial && history.redo(scene), "invalid cone corrupted history");

        LightingState mist;
        mist.rotation = {5.f, 10.f, 15.f};
        mist.scale = {-1.f, 2.f, .05f};
        mist.fog = FogMedium{FogMediumShape::Sphere, .86f, {.8f, .7f, .66f}, .5f, 3.5f,
            FogDensityProfile{.2f, {.11f, -.2f, .25f}, .15f}};
        const auto fog = objects.add(mist);
        auto duplicate = edited;
        duplicate.light->enabled = false;
        const auto copy = objects.add(duplicate);
        require(fog && copy && objects.remove(id) && !scene.findNode(id) && history.undo(scene) &&
            scene.findNode(id) == lamp && history.redo(scene) && !scene.findNode(id) && scene.findNode(copy),
            "removing a preset light changed another node or lost identity");
        require(history.undo(scene) && scene.getRootChildren().front().get() == lamp &&
            extractRenderFrameInput(scene).spotLights.front()->getIntensity() == 25.f && history.redo(scene),
            "undo changed the lighting priority");
        const auto file = folder / "lighting.renderproj";
        require(document.save(file) && !document.hasUnsavedChanges(), "could not save lighting project");
        // 删除预设灯后，其下一项被外部拆走或改挂。撤销应可重试，不能插回半个节点或越过保存点。
        auto missing = scene.detach(scene.findNode(fog));
        const auto rejectedUndo = [&] {
            return !history.undo(scene) && history.atSavePoint() && history.canUndo() && !history.canRedo() &&
                !document.hasUnsavedChanges() && !scene.findNode(id);
        };
        require(missing && rejectedUndo(), "undo with missing sibling changed the scene or history");
        auto parent = std::make_unique<SceneNode>("replacement parent");
        auto* rig = parent.get();
        require(scene.attach(std::move(parent)) && scene.attach(std::move(missing), rig) && rejectedUndo(),
            "undo with reparented sibling changed the scene or history");
        require(scene.reparent(scene.findNode(fog)) && scene.moveBefore(*scene.findNode(fog), *scene.findNode(copy)) &&
            history.undo(scene) && scene.getRootChildren().front().get() == lamp && history.redo(scene) && history.atSavePoint(),
            "undo could not retry after restoring the original sibling");
        const auto bytes = read(file);
        require(!document.save(file) && read(file) == bytes && history.atSavePoint() && scene.detach(rig),
            "an unregistered empty node was silently lost on save");
        require(bytes.find("render-project-v4 ") == 0 && bytes.find("\nlighting 1 3\n") != std::string::npos,
            "lighting was not written as a versioned section");

        Scene other("lighting");
        auto* otherLamp = preset(other);
        const auto originalId = otherLamp->getId();
        ProjectDocument opened(other, assets, "lighting");
        const auto resaved = moved / "lighting.renderproj";
        require(opened.open(file) && other.getRootChildren().size() == 2 && !other.findNode(originalId) &&
            LightingState::capture(*other.getRootChildren()[0]) == mist &&
            LightingState::capture(*other.getRootChildren()[1]) == duplicate &&
            opened.save(resaved) && read(resaved) == bytes, "light or fog state changed after re-open");
        require(history.undo(scene) && document.hasUnsavedChanges(), "undo after save lost the dirty flag");
        const auto reject = [&](std::string data) {
            const auto bad = folder / "broken-lighting.renderproj";
            std::ofstream(bad, std::ios::binary) << data;
            require(!document.open(bad) && scene.findNode(id) == lamp && scene.findNode(fog) && scene.findNode(copy) &&
                LightingState::capture(*lamp) == edited && history.canRedo() && document.hasUnsavedChanges(),
                "failed project read partially applied light changes");
        };
        auto corrupted = bytes;
        corrupted.replace(bytes.find("preset/Spot Light"), 6, "broken");
        reject(corrupted);
        corrupted = bytes;
        corrupted.replace(bytes.find(" 3.5 "), 5, " nan ");
        reject(corrupted);
        reject(bytes + "unexpected\n");
        require(history.redo(scene) && !document.hasUnsavedChanges(), "redo after failed read lost save point");

        // 反复打开同一份文件不能重复生成灯和雾，缺段或版本错误也不能污染现场。
        require(document.open(file) && scene.getRootChildren().size() == 2 && !scene.findNode(id) &&
            document.open(file) && scene.getRootChildren().size() == 2 &&
            document.save(resaved) && read(resaved) == bytes, "reopen duplicated lights or lost deletion");
        for (auto version : {"render-project-v1", "render-project-v2", "render-project-v3"}) {
            auto invalid = bytes;
            invalid.replace(0, 17, version);
            const auto prior = folder / "prior.renderproj";
            std::ofstream(prior, std::ios::binary) << invalid;
            require(!ProjectDocument::filePreset(prior) && !document.open(prior) &&
                scene.getRootChildren().size() == 2 && !document.hasUnsavedChanges(),
                "unsupported project version was accepted");
        }
    }

    void verifyEmitterAppearance() {
        // 保留外观槽及其材质编辑，移除照明组件并从独立的预设重新打开。
        AssetManager assets(context, ".");
        const auto addLamp = [&](Scene& scene) {
            const auto emitter = addViewerPointLight(scene, assets, "Blue Point Light",
                {0, 1, 2}, {0, 0, 1}, 7.f, 4.f, {0, 0, 9});
            return scene.findNode(emitter.nodeId);
        };
        Scene scene("emitter");
        auto* lamp = addLamp(scene);
        ProjectDocument project(scene, assets, "emitter");
        auto target = MaterialTarget::capture(scene, *lamp->getMeshes().front(), MaterialScope::Instance).value();
        const auto file = folder / "emitter.renderproj";
        require(editMaterial(project.history(), scene, target, {{"roughness", .42f}}) &&
            project.lighting().remove(lamp->getId()) && !lamp->getLight() && project.history().undo(scene) &&
            lamp->getLight()->intensity == 7.f && project.history().redo(scene) && project.save(file),
            "could not remove only the illumination of a mesh emitter");
        Scene other("emitter");
        const auto* copy = addLamp(other);
        ProjectDocument reopened(other, assets, "emitter");
        require(reopened.open(file) && !copy->getLight() && extractRenderFrameInput(other).pointLights.empty() &&
            copy->getMeshes().front()->resolvedMaterial().roughness == .42f &&
            copy->getMeshes().front()->resolvedMaterial().emissiveColor.b == 9.f,
            "project restored a removed light or lost its mesh material");
    }

    void verifyFixedProject() {
        const auto fixtureFolder = folder / "fixed";
        fs::create_directories(fixtureFolder);
        const auto fixture = fixtureFolder / "saved.renderproj";
        const auto modelFile = fixtureFolder / "two copies.gltf";
        const auto roundTrip = fixtureFolder / "resaved.renderproj";
        fs::copy_file("tests/fixtures/imported-pair.renderproj", fixture);
        {
            // 固定项目记录的是 LF 版本模型的字节摘要，还原 Git 检出可能转换的行尾。
            std::ifstream input("tests/fixtures/uv_sampler.gltf");
            std::ofstream output(modelFile, std::ios::binary);
            for (std::string line; std::getline(input, line);) {
                output << line;
                if (!input.eof()) output.put('\n');
            }
            require(input.eof() && bool(output), "could not copy the fixed model fixture");
        }
        const auto verifyRestored = [](Scene& scene) {
            const auto nodes = scene.getMeshNodes();
            require(nodes.size() == 2, "fixed project lost an instance");
            const auto& first = *nodes.at(0)->getMeshes().front();
            const auto& second = *nodes.at(1)->getMeshes().front();
            require(first.sourceModel && first.sourceModel == second.sourceModel &&
                first.geometryAsset()->resource == second.geometryAsset()->resource && first.effectiveMaterialAsset() == second.effectiveMaterialAsset(),
                "fixed project lost shared model, mesh or material identity");
            const auto a = first.resolvedMaterial();
            const auto b = second.resolvedMaterial();
            const glm::vec3 red(1, 0, 0);
            require(a.roughness == .625f && b.roughness == .625f && a.diffuseColor == red &&
                b.diffuseColor != red && !a.emissiveMap && b.emissiveMap && !second.hasMaterialOverrides(),
                "fixed project lost a shared or instance material override");
        };
        {
            AssetManager assets(context, fixtureFolder.generic_string());
            Scene scene("fixed reopen");
            ProjectDocument project(scene, assets, "empty");
            const auto opened = project.open(fixture);
            require(opened, project.status().c_str());
            verifyRestored(scene);
            require(project.save(roundTrip), "fixed project save failed");
            require(read(roundTrip) == read(fixture), "project fields or fingerprints changed on save");
        }
        {
            AssetManager assets(context, fixtureFolder.generic_string());
            Scene scene("fixed cold round trip");
            ProjectDocument project(scene, assets, "empty");
            require(project.open(roundTrip), "saved fixed project did not reopen in a fresh asset manager");
            verifyRestored(scene);
            // 用等长的 JSON 空白替换，确保来源检查能识别原始字节变化。
            const auto sourceSize = fs::file_size(modelFile);
            auto sourceBytes = read(modelFile);
            require(!sourceBytes.empty() && sourceBytes.back() == '\n', "unexpected fixed model fixture ending");
            sourceBytes.back() = ' ';
            std::ofstream(modelFile, std::ios::binary) << sourceBytes;
            require(fs::file_size(modelFile) == sourceSize && read(modelFile) == sourceBytes,
                "could not create the same-length source witness");
            require(!project.open(fixture) && project.status().find("Model source changed") != std::string::npos,
                "a changed model was accepted by a live fixed project");
            verifyRestored(scene);
        }
        {
            AssetManager assets(context, fixtureFolder.generic_string());
            Scene scene("fixed cold changed source");
            ProjectDocument project(scene, assets, "empty");
            require(!project.open(fixture) && project.status().find("Mesh source mismatch") != std::string::npos &&
                scene.getRootChildren().empty(),
                "fixed source mismatch published candidate instances");
        }
    }

    // 运行时重排两个预设槽后仍须按原槽恢复实例覆盖。
    void verifyPresetSlots() {
        AssetManager assets(context, ".");
        Scene scene("compatibility");
        auto node = std::make_unique<SceneNode>("Sample");
        auto* mounted = node.get();
        for (int i = 0; i < 2; ++i) {
            auto mesh = std::make_unique<Mesh>();
            mesh->publishSourceMaterial(std::make_shared<MaterialAsset>());
            node->addMesh(std::move(mesh));
        }
        require(scene.attach(std::move(node)), "preset preset attachment failed");
        ProjectDocument preset(scene, assets, "preset");
        auto& first = *mounted->getMeshes()[0];
        auto& second = *mounted->getMeshes()[1];
        const auto file = folder / "preset.renderproj";
        first.effectiveMaterialAsset()->material.roughness = .625f;
        require(first.setMaterialOverride("baseColor", glm::vec3(1, 0, 0)) && preset.save(file),
            "could not save the preset slot fixture");
        first.effectiveMaterialAsset()->material.roughness = 1.f;
        first.resetMaterialInstance();
        require(mounted->swapMeshes(first.slotId(), second.slotId()) &&
            setMeshMaterial(preset.history(), scene, first, second.effectiveMaterialAsset()) && preset.open(file) &&
            !preset.history().canUndo() && !first.hasMaterialBindingOverride() && first.hasMaterialOverrides() &&
            first.resolvedMaterial().roughness == .625f && first.resolvedMaterial().diffuseColor == glm::vec3(1, 0, 0) &&
            !second.hasMaterialOverrides(), "preset material section followed display order");
        require(preset.save(file) && preset.open(file) && first.resolvedMaterial().roughness == .625f,
            "preset material section did not round trip");
        const auto saved = read(file);
        const auto slot = saved.find("slot \"preset/6:Sample/0\"");
        require(slot != std::string::npos, "missing saved slot");
        const auto originalKey = saved.find("Sample/0", saved.find("Sample/0", slot) + 1);
        const auto assignedKey = saved.find("Sample/0", originalKey + 1);
        require(originalKey != std::string::npos && assignedKey != std::string::npos &&
            setMeshVisible(preset.history(), scene, first, false), "invalid binding fixture");
        for (auto position : {originalKey, assignedKey}) {
            auto invalid = saved;
            // 原始绑定指向另一个有效资产，或当前绑定指向不存在的资产，两者都应整批拒绝。
            invalid[position + 7] = position == originalKey ? '1' : '9';
            std::ofstream(file, std::ios::binary) << invalid;
            require(!preset.open(file) && !first.visible && preset.history().canUndo() &&
                !first.hasMaterialBindingOverride(), "invalid binding changed the scene");
        }
    }

    // 原目录和迁移目录使用同一相对模型名与持久身份。后续用例故意改写各自目录中的文件。
    void verifyRelocation() {
        const auto path = folder / "saved.renderproj";
        const auto source = folder / "two copies.gltf";
        const auto copy = moved / source.filename();
        const ModelSource identified{source.filename().string(), newPersistentId(), {false}};
        fs::copy_file("tests/fixtures/uv_sampler.gltf", source);
        fs::copy_file(source, copy);
        verifyModelDrop(identified);
        const auto saved = verifyAtomicSave(path, source, copy, identified);
        verifyMovedModel(path, source, copy, identified, saved);
        verifyPresetAndPlayback(path);
        verifyAnonymousNodes(source);
    }

    const glm::vec3 red{1.f, 0.f, 0.f};

    void verifyModelDrop(const ModelSource& identified) {
        AssetManager assets(context, folder.generic_string());
        Scene scene("Model drop");
        const auto model = assets.loadModelAsset(identified);
        ProjectDocument doc(scene, assets, "drop", ProjectDocument::PresetModel{model, newPersistentId()});
        const auto& mesh = *scene.getMeshNodes().front()->getMeshes().front();
        auto& history = doc.history();
        const auto drag = AssetDrag::capture(scene, mesh, AssetKind::Model, nullptr).value();
        Scene other("Other");
        ProjectDocument switched(other, assets, "other");
        using Result = AssetDropResult;
        require(switched.dropAsset(drag, nullptr).result == Result::Expired && !switched.hasUnsavedChanges() &&
            doc.dropAsset(drag, scene.getMeshNodes().front()->getMeshes().front().get()).result == Result::WrongKind &&
            !doc.hasUnsavedChanges(), "model drop crossed project or slot");
        const auto drop = doc.dropAsset(drag, nullptr);
        const auto file = folder / "drop.renderproj";
        require(drop.result == Result::Applied && drop.root && scene.getRootChildren().size() == 2 &&
            scene.getMeshNodes().back()->getMeshes().front()->sourceModel == model &&
            doc.hasUnsavedChanges() && history.undo(scene) && !scene.findNode(drop.root) &&
            !doc.hasUnsavedChanges() && history.redo(scene) && scene.findNode(drop.root) && doc.save(file),
            "model instance undo lost registration");
        const auto& added = *scene.getMeshNodes().back()->getMeshes().front();
        const auto stale = AssetDrag::capture(scene, added, AssetKind::Model, nullptr).value();
        const auto contents = read(file);
        require(history.undo(scene) && doc.hasUnsavedChanges() && history.redo(scene) && !doc.hasUnsavedChanges() &&
            doc.dropAsset(stale, nullptr).result == Result::Expired && doc.save(file) && contents == read(file),
            "reattached instance lost its persistent ID or accepted stale drop");
        Scene restored("Restore");
        ProjectDocument reopen(restored, assets, "drop");
        require(reopen.open(file) && restored.getRootChildren().size() == 2 && !reopen.hasUnsavedChanges(),
            "dropped model did not reopen");
        std::cout << "Asset drop: same runtime root " << drop.root << ", identical project bytes, two instances reopened\n";
    }

    std::string verifyAtomicSave(const fs::path& path, const fs::path& source, const fs::path& copy,
        const ModelSource& identified) {
        std::string saved;
        AssetManager assets(context, folder.generic_string());
        Scene scene("save");
        ProjectDocument project(scene, assets, "empty");
        auto model = assets.loadModelAsset(identified);
        require(!project.hasUnsavedChanges() && model && project.attachModel(*model) &&
            project.attachModel(*model) && project.hasUnsavedChanges(), "model registration did not dirty the project");
        const auto nodes = scene.getMeshNodes();
        auto& a = *nodes.at(0)->getMeshes().front();
        auto& b = *nodes.at(1)->getMeshes().front();
        auto shared = MaterialTarget::capture(scene, a, MaterialScope::Shared).value();
        auto local = MaterialTarget::capture(scene, a, MaterialScope::Instance).value();
        require(editMaterial(project.history(), scene, shared, {{"roughness", .625f}}) &&
            editMaterial(project.history(), scene, local, {{"baseColor", red}, {"map.emissive", MaterialTexture{}}}),
            "atomic save setup failed");
        if (!project.save(path)) throw std::runtime_error("initial save: " + project.status());
        require(!project.hasUnsavedChanges() && project.history().canUndo(), "save point mismatch");
        if (!project.save(path)) throw std::runtime_error("atomic replace: " + project.status());
        saved = read(path);
        // 模拟占用目标文件的读者。允许其他读取，但不允许替换，确保失败发生在最终改名时。
#ifdef _WIN32
        {
            auto& history = project.history();
            require(editMaterial(history, scene, shared, {{"roughness", .375f}}) &&
                editMaterial(history, scene, shared, {{"roughness", .5f}}) && history.undo(scene), "lock setup failed");
            const auto temporaryCount = [&] {
                std::size_t count = 0;
                for (const auto& item : fs::directory_iterator(folder)) count += item.path().extension() == ".tmp";
                return count;
            };
            const auto count = temporaryCount();
            auto* locked = _wfsopen(path.c_str(), L"rb", _SH_DENYNO);
            require(locked != nullptr, "cannot lock project destination");
            const bool replaced = project.save(path);
            std::fclose(locked);
            require(!replaced && project.status().find("Could not replace") != std::string::npos &&
                read(path) == saved && temporaryCount() == count && history.canRedo() && history.canUndo() &&
                !history.atSavePoint() && b.resolvedMaterial().roughness == .375f &&
                history.redo(scene) && history.undo(scene) && history.undo(scene) && history.atSavePoint() &&
                project.save(path) && read(path) == saved, "failed replacement lost the file, temporary or branch");
            std::cout << "Atomic replacement: locked destination preserved bytes, temp count and redo, retry passed\n";
        }
#endif
        require(!saved.empty() && saved.find(folder.generic_string()) == std::string::npos, "project paths not portable");
        require(project.history().undo(scene) && project.hasUnsavedChanges() && !a.hasMaterialOverrides() &&
            project.open(path) && !project.hasUnsavedChanges() &&
            a.resolvedMaterial().diffuseColor == red && !b.hasMaterialOverrides() && !project.history().canRedo(),
            "same-document reload failed");
        WorkbenchSelection selection;
        selection.choose(scene, {nodes[0]->getId(), a.slotId()});
        const auto preserved = [&] {
            selection.sync(scene);
            return selection.primary().mesh(scene) == &a && scene.getMeshNodes().size() == 2 &&
                a.resolvedMaterial().diffuseColor == red && !b.hasMaterialOverrides() &&
                read(path) == saved && project.history().atSavePoint() && project.history().canRedo();
        };
        const auto imagePath = folder / "paint.ppm";
        std::ofstream(imagePath, std::ios::binary) << "P6\n1 1\n255\nRGB";
        const auto image = assets.loadTexture2D("paint.ppm", true);
        const auto painted = folder / "paint.renderproj";
        auto brush = MaterialTarget::capture(scene, a, MaterialScope::Instance).value();
        require(image && editMaterial(project.history(), scene, brush, {{"map.baseColor", image}}) &&
            project.save(painted) && project.history().undo(scene) && project.save(path) && preserved(),
            "missing texture guard setup failed");
        const auto paintBytes = read(painted);
        fs::remove(imagePath);
        require(!project.open(painted) && project.missingAsset() &&
            project.missingAsset()->kind == ProjectDocument::MissingAsset::Kind::Image &&
            project.missingAsset()->uri == "paint.ppm" && read(painted) == paintBytes && preserved(),
            "missing texture consumed the history or replaced the scene");
        const auto broken = folder / "malformed.renderproj";
        auto unquoted = saved;
        unquoted.replace(unquoted.find("\"empty\""), 7, "empty");
        std::ofstream(broken, std::ios::binary) << unquoted;
        require(!ProjectDocument::filePreset(broken) && !project.open(broken) && !project.missingAsset() &&
            preserved(), "unquoted preset accepted or stale missing asset retained");
        std::ofstream(broken, std::ios::binary) << saved.substr(0, saved.size() - 3);
        require(!project.open(broken) && !project.missingAsset() && preserved(),
            "truncated document reported a missing file or changed live data");
        std::ofstream(imagePath, std::ios::binary) << "P6\n1 1\n255\nRGB";
        {
            AssetManager otherAssets(context, folder.generic_string());
            Scene retry("retry");
            ProjectDocument fresh(retry, otherAssets, "empty");
            require(fresh.open(painted) && !fresh.missingAsset() && retry.getMeshNodes().size() == 2 &&
                retry.getMeshNodes()[0]->getMeshes().front()->resolvedMaterial().diffuseMap &&
                read(painted) == paintBytes, "restored image did not load in a new asset manager");
        }
        fs::remove(source);
        require(!project.open(path) && project.missingAsset() &&
            project.missingAsset()->kind == ProjectDocument::MissingAsset::Kind::Model &&
            project.missingAsset()->uri == identified.path && preserved(), "missing model did not leave a diagnostic");
        std::cout << "Missing model/image and truncated file: selection, history, saved bytes retained, image retried\n";
        require(editMaterial(project.history(), scene, shared, {{"roughness", .25f}}) &&
            !project.save(path) && project.hasUnsavedChanges() && read(path) == saved &&
            project.history().undo(scene) && !project.hasUnsavedChanges(),
            "failed save modified the previous file or checkpoint");
        const auto removed = scene.detach(nodes[0]);
        fs::copy_file(copy, source);
        require(removed && !project.open(path) && !b.hasMaterialOverrides(), "missing object rebound by order");
        return saved;
    }

    void verifyMovedModel(const fs::path& path, const fs::path& source, const fs::path& copy,
        const ModelSource& identified, const std::string& saved) {
        AssetManager assets(context, moved.generic_string());
        Scene scene("reopen");
        ProjectDocument reopened(scene, assets, "empty");
        const auto target = moved / path.filename();
        std::ofstream(target, std::ios::binary) << saved << "broken";
        require(!reopened.open(target) && scene.getRootChildren().empty(), "invalid project left attached objects");
        std::ofstream(target, std::ios::binary) << saved;
        // 仅改变具名模型的文件内容，不改变模型路径、资产 ID、网格名或顶点。
        std::ofstream(copy, std::ios::app | std::ios::binary) << " ";
        require(!reopened.open(target) && scene.getRootChildren().empty() &&
            reopened.status().find("Mesh source mismatch at instance/") != std::string::npos,
            "named model source version mismatch was ignored");
        fs::copy_file(source, copy, fs::copy_options::overwrite_existing);
        require(reopened.open(target) && scene.getRootChildren().size() == 2, "fresh project failed to reopen");
        const auto nodes = scene.getMeshNodes();
        auto& a = *nodes.at(0)->getMeshes().front();
        auto& b = *nodes.at(1)->getMeshes().front();
        require(a.sourceModel->version.assetId == identified.id && !a.sourceModel->version.options.flipUVs &&
            a.geometryAsset()->resource == b.geometryAsset()->resource && a.effectiveMaterialAsset() == b.effectiveMaterialAsset() &&
            a.resolvedMaterial().diffuseColor == red && b.resolvedMaterial().diffuseColor != red &&
            !a.resolvedMaterial().emissiveMap && b.resolvedMaterial().emissiveMap &&
            a.resolvedMaterial().roughness == .625f && b.resolvedMaterial().roughness == .625f,
            "project mixed instance and shared state");
        auto shared = MaterialTarget::capture(scene, b, MaterialScope::Shared).value();
        require(editMaterial(reopened.history(), scene, shared, {{"roughness", .25f}}) &&
            a.resolvedMaterial().roughness == .25f && reopened.history().undo(scene) &&
            a.resolvedMaterial().roughness == .625f, "reopened project did not inherit or undo");
    }

    void verifyPresetAndPlayback(const fs::path& path) {
        AssetManager assets(context, ".");
        Scene scene("floor");
        auto* mesh = createViewerFloor(scene, assets);
        ProjectDocument project(scene, assets, "floor");
        auto target = MaterialTarget::capture(scene, *mesh, MaterialScope::Instance).value();
        const auto floor = folder / "floor.renderproj";
        require(editMaterial(project.history(), scene, target, {{"baseColor", red}}) && project.save(floor) &&
            project.history().undo(scene) && project.open(floor) && mesh->resolvedMaterial().diffuseColor == red &&
            !project.open(path), "preset restore or mismatch handling failed");
        const auto fileBeforeEdit = read(floor);
        auto& node = *scene.getMeshNodes().front();
        auto& transform = node.getTransform();
        const auto before = transform.localPosition();
        const auto editNode = [&](const glm::vec3& position, bool visible) {
            NodeTransform value(node);
            value.position = position;
            value.visible = visible;
            require(project.transforms().previewLocal({node.getId()}, value) &&
                project.transforms().finish(true), "node transform command failed");
        };
        editNode(before, false);
        editNode(before + glm::vec3(1.f, 0.f, 0.f), false);
        require(project.hasUnstoredSceneEdits() && project.hasUnsavedChanges(), "changed node passed as saved");
        require(project.history().undo(scene) && transform.localPosition() == before && !node.isVisibleSelf() &&
            project.hasUnstoredSceneEdits() && project.hasUnsavedChanges(), "partially restored node passed as clean");
        require(project.history().undo(scene) && node.isVisibleSelf(), "visibility undo failed");
        require(!project.hasUnstoredSceneEdits() && !project.hasUnsavedChanges() && project.save(floor),
            "restoring the complete node left unsaved edits");
        require(read(floor) == fileBeforeEdit, "restoring the same values changed file data");
        editNode(before + glm::vec3(1, 0, 0), false);
        require(project.save(floor) && !project.hasUnsavedChanges(), "ordinary floor save rejected");
        editNode(before, true);
        require(project.open(floor) && !node.isVisibleSelf() && transform.localPosition().x == before.x + 1.f &&
            !project.hasUnsavedChanges(), "ordinary floor save lost data");
        editNode(before, true);

        const auto animated = assets.loadModelAsset("tests/fixtures/two_joints_morph.gltf");
        require(animated && project.attachModel(*animated) && project.save(floor) && !project.hasUnsavedChanges(),
            "could not save animated fixture");
        const auto root = scene.getRootChildren().back()->getId();
        ModelPlaybackState playback;
        playback.sample.first = ModelClipSample{0, .25};
        playback.playing = true;
        playback.morphOverrides[{animated->animations.at(0).tracks.at(1).node, 0, 0}] = .75f;
        require(scene.setModelPlayback(root, playback) && scene.advanceModelPlaybacks(.25) == 1 &&
            !project.hasUnsavedChanges(), "session playback or morph dirtied the project");
        auto* joint = scene.findModelNode(root, animated->animations.at(0).tracks.at(1).node);
        require(joint && joint->getId() != root && !project.reparent({joint->getId()}, 0, ProjectDocument::Keep::Local) &&
            !project.hasUnsavedChanges(), "detached an animated joint");
        auto* originalParent = joint->getParent();
        const auto originalFile = read(floor);
        require(scene.reparent(joint) && !project.save(floor) && read(floor) == originalFile &&
            scene.reparent(joint, originalParent), "external skeleton change silently saved");
        const auto pose = scene.modelPlayback(root)->pose();
        require(project.reparent({root}, node.getId(), ProjectDocument::Keep::Local) &&
            scene.modelPlayback(root)->pose() == pose && project.history().undo(scene) && !project.hasUnsavedChanges(),
            "moving the complete instance lost animation or save point");
        const auto copied = project.duplicateObject(root);
        require(copied && !project.duplicateObject(joint->getId()) && !project.removeObject(joint->getId()) &&
            scene.modelPlayback(copied) != scene.modelPlayback(root) &&
            scene.modelPlayback(copied)->state().morphOverrides == playback.morphOverrides &&
            scene.findModelNode(copied, animated->animations.at(0).tracks.at(1).node) != joint &&
            scene.stepModelPlayback(copied, .25) && scene.modelPlayback(root)->pose() == pose &&
            scene.modelPlayback(copied)->pose() != pose && project.history().undo(scene) && !scene.findNode(copied),
            "copied skeleton referenced the old playback");
        auto& history = project.history();
        const auto beforeClock = scene.modelPlayback(root)->state();
        auto edit = beforeClock;
        edit.playing = false;
        edit.looping = false;
        edit.rate = 1.25;
        edit.sample.first->seconds = .125;
        edit.sample.second = ModelClipSample{1, .25};
        edit.sample.blend = .375f;
        auto& drag = project.playbackPreview();
        require(drag.update(root, edit) && !project.save(floor) && !history.undo(scene) && drag.finish(false) &&
            !project.hasUnsavedChanges() && history.canRedo() && scene.modelPlayback(root)->state().rate == beforeClock.rate,
            "cancelled playback edit lost redo");
        require(drag.update(root, edit), "playback edit refused");
        edit.sample.first->seconds = .375;
        edit.morphOverrides.begin()->second = -.35f;
        require(drag.update(root, edit) && drag.finish(true) && history.undo(scene) &&
            scene.modelPlayback(root)->state().rate == beforeClock.rate && !project.hasUnsavedChanges() &&
            history.redo(scene) && project.hasUnsavedChanges() && project.save(floor),
            "animation gesture did not merge or save");
        const auto savedAnimation = read(floor);
        const auto sample = scene.modelPlayback(root)->pose();
        auto invalidEdit = edit;
        invalidEdit.sample.first->seconds = 1.e10;
        require(!editPlayback(history, scene, root, invalidEdit) && history.atSavePoint(),
            "out-of-range time was clamped into the project");
        const auto cold = folder / "bad-playback.renderproj";
        const auto reject = [&](const std::string& from, const std::string& to) {
            auto damaged = savedAnimation;
            const auto field = damaged.find(from, damaged.find("animation 1 "));
            require(field != std::string::npos, "animation record missing");
            damaged.replace(field, from.size(), to);
            std::ofstream(cold, std::ios::binary) << damaged;
            require(!project.open(cold) && history.atSavePoint() && history.canUndo() &&
                scene.modelPlayback(root)->pose() == sample && read(floor) == savedAnimation,
                "broken playback replaced current state");
        };
        reject("clip/", "missing/");
        reject("morph/", "missing/");
        reject(" 1.25 ", " nan ");
        reject(" 1.25 ", " 1.25 2 ");
        Scene restored("Playback");
        createViewerFloor(restored, assets);
        ProjectDocument opened(restored, assets, "floor");
        require(opened.open(floor) && restored.getRootChildren().size() == 2, "cannot restore animation");
        const auto played = restored.getRootChildren().back()->getId();
        const auto* player = restored.modelPlayback(played);
        require(player && player->state().sample.first && player->state().sample.second &&
            player->state().sample.first->seconds == .375 && player->state().sample.second->clip == 1 &&
            player->state().sample.second->seconds == .25 && player->state().sample.blend == .375f &&
            player->state().rate == 1.25 && !player->state().looping && !player->state().playing &&
            player->state().morphOverrides == edit.morphOverrides && player->pose()->nodes.size() == sample->nodes.size(),
            "playback state or morph binding changed on reopen");
        for (std::size_t i = 0; i < sample->nodes.size(); ++i)
            require(player->pose()->nodes[i].local == sample->nodes[i].local &&
                player->pose()->nodes[i].morphWeights == sample->nodes[i].morphWeights,
                "double-baked animation or missing morph weight");
        auto running = edit;
        running.playing = true;
        auto& replay = opened.history();
        require(editPlayback(replay, restored, played, running) && opened.save(cold) &&
            restored.advanceModelPlaybacks(100.) == 1 && !player->state().playing &&
            !opened.hasUnsavedChanges(), "natural end dirtied playback");
        auto stopped = player->state();
        stopped.rate = 2.;
        require(editPlayback(replay, restored, played, stopped) && replay.undo(restored) && replay.canRedo() &&
            replay.atSavePoint(), "end frame no-op setup failed");
        const auto last = player->stepped(1. / 30.);
        require(last && editPlayback(replay, restored, played, *last) && replay.canRedo() && !opened.hasUnsavedChanges(),
            "end frame step changed history");
        require(replay.undo(restored) &&
            replay.redo(restored) && replay.redo(restored) && !player->state().playing && player->state().rate == 2.,
            "natural end broke playback redo");
        const auto fixed = folder / "fixed.renderproj";
        require(opened.save(fixed), "fixed sampling setup failed");
        const auto configured = read(fixed);
        const auto endPose = player->pose();
        require(restored.samplePlaybackAt(played, 0.) && player->pose() != endPose &&
            player->state().sample.first->seconds == stopped.sample.first->seconds &&
            player->state().sample.second->seconds == stopped.sample.second->seconds &&
            player->state().morphOverrides == stopped.morphOverrides && player->state().rate == 2. &&
            !player->state().looping && opened.save(fixed) && read(fixed) == configured &&
            restored.setModelPlayback(played, stopped) && player->pose()->nodes[0].local == endPose->nodes[0].local,
            "capture time overwrote project playback configuration");
        require(restored.samplePlaybackAt(played, 0.), "cannot sample fixed display pose");
        const auto previewPose = player->pose();
        const auto generation = restored.findNode(played)->motionGeneration();
        // 固定采集姿态与存档中的时间轴不同，零步长和乘速溢出都不能发布后者。
        const auto overflow = std::numeric_limits<double>::max();
        require(restored.stepModelPlayback(played, 0.) && player->pose() == previewPose &&
            !player->stepped(overflow) && !restored.stepModelPlayback(played, overflow) &&
            player->pose() == previewPose && restored.findNode(played)->motionGeneration() == generation,
            "zero or overflowing step replaced the captured pose");
        require(opened.playbackPreview().update(played, edit) && opened.playbackPreview().finish(false) &&
            restored.modelPlayback(played)->pose() == previewPose && !opened.hasUnsavedChanges(),
            "preview cancellation lost the fixed display pose");
        std::cout << "Playback: two clips, independent times, sample and morph exact, invalid keys rejected, end redo passed\n";
    }

    void verifyAnonymousNodes(const fs::path& source) {
        AssetManager assets(context, folder.generic_string());
        const auto file = folder / "anonymous.renderproj";
        const auto original = read("tests/fixtures/uv_sampler.gltf");
        const auto writeNodes = [&](bool reverse) {
            auto json = original;
            const auto first = json.find(R"("nodes":)");
            const auto last = json.find(R"("scenes":)", first);
            // 两个匿名父节点的具名子节点使用同一具名网格，只有父节点位置能区分左右。
            const auto side = [](int x) { return R"({"translation":[)" + std::to_string(x) + ",0,0],"; };
            const auto nodes = R"("nodes":[{"name":"Root","children":[1,2]},)" +
                side(reverse ? 2 : -2) + R"("children":[3]},)" + side(reverse ? -2 : 2) +
                R"("children":[4]},{"name":"Child","mesh":0},{"name":"Child","mesh":0}],)";
            json.replace(first, last - first, nodes);
            std::ofstream(source, std::ios::binary) << json;
        };
        writeNodes(false);
        auto model = assets.loadModelAsset(source.filename().string());
        Scene scene("anonymous");
        ProjectDocument doc(scene, assets, "anonymous");
        require(model && model->root->children.at(0)->generatedName &&
            !model->meshes.front()->meshKey.empty() && !model->meshes.front()->materialKey.empty() &&
            doc.attachModel(*model), "anonymous node fixture failed");
        auto* left = scene.getMeshNodes().at(0);
        auto& mesh = *left->getMeshes().front();
        require(mesh.setMaterialOverride("baseColor", red) && doc.save(file), "anonymous save failed");
        const auto before = read(file);
        left->SetName("Renamed");
        require(!doc.save(file) && read(file) == before, "renamed node overwrote a valid document");
        left->SetName("Child");
        left->addMesh(std::make_unique<Mesh>(mesh));
        require(!doc.save(file) && read(file) == before, "additional slot overwrote a valid document");
        for (bool reverse : {false, true}) {
            writeNodes(reverse);
            AssetManager fresh(context, folder.generic_string());
            Scene opened("anonymous");
            ProjectDocument project(opened, fresh, "anonymous");
            if (reverse) {
                require(!project.open(file) && opened.getRootChildren().empty(), "anonymous reorder retargeted an edit");
            } else {
                require(project.open(file) && opened.getMeshNodes().at(0)->getMeshes().front()->resolvedMaterial().diffuseColor == red &&
                    !opened.getMeshNodes().at(1)->getMeshes().front()->hasMaterialOverrides(), "anonymous reload failed");
            }
        }
    }
};

void verifyProjectDocument(RenderContext& context) {
    ProjectCases(context).run();
    std::cout << "Project saved, replaced, rolled back and reopened under moved root with two instances\n";
}

void verifyNonFiniteMaterialSection(RenderContext& context) {
    AssetManager assets(context, ".");
    Scene scene("Legacy material");
    auto asset = std::make_shared<MaterialAsset>();
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    asset->material.roughness = nan;
    asset->material.emissiveColor = {nan, .2f, .3f};
    asset->material.normalUV.rotation = nan;
    const auto base = asset->material;
    auto node = std::make_unique<SceneNode>();
    for (int i = 0; i < 2; ++i) {
        auto mesh = std::make_unique<Mesh>();
        mesh->publishSourceMaterial(asset);
        node->addMesh(std::move(mesh));
    }
    auto& a = *node->getMeshes()[0];
    auto& b = *node->getMeshes()[1];
    require(scene.attach(std::move(node)), "legacy setup failed");
    ProjectMaterials section;
    EditHistory history;
    a.ensureMaterialInstance();
    auto mismatch = base;
    mismatch.emissiveColor.g = .5f;
    const auto target = MaterialTarget::capture(scene, a, MaterialScope::Shared).value();
    require(editMaterial(history, scene, target, {{"roughness", .5f}}) &&
        section.bind(scene, a, "a", "shared", base) && !section.bind(scene, b, "b", "shared", mismatch) &&
        section.bind(scene, b, "b", "shared", base), "old NaN confused shared binding");
    std::stringstream file;
    require(section.write(file, scene, assets) && file.str().find("emissive") == std::string::npos &&
        file.str().find("uv.normal") == std::string::npos, "unchanged legacy NaN serialized");
    asset->material.name = "Current name";
    require(history.undo(scene) && std::isnan(asset->material.roughness) &&
        section.restore(file, scene, assets, history) && asset->material.roughness == .5f &&
        a.resolvedMaterial().roughness == .5f && std::isnan(asset->material.emissiveColor.r) &&
        asset->material.name == "Current name",
        "legacy correction or metadata lost");
}

}
