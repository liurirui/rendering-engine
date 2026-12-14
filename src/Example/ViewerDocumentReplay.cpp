#include "ViewerLightingReplay.h"
#include "ViewerSession.h"
#include <Application/ProjectAnimation.h>
#include <Engine/Base/Logger.h>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <stdexcept>

namespace realtimerenderingengine {
namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

using Id = SceneNode::Id;

Mesh& actorMesh(Scene& scene, Id root) {
    for (auto* node : scene.getMeshNodes()) {
        if (scene.modelPlaybackRootId(node->getId()) == root && node->getMeshes().size() == 1)
            return *node->getMeshes().front();
    }
    throw std::runtime_error("Missing actor mesh");
}

void place(ProjectDocument& document, const SceneNode& node, float x) {
    NodeTransform value(node);
    value.position = {x, 0, 0};
    auto& edits = document.transforms();
    require(edits.previewLocal({node.getId()}, value) && edits.finish(true), "Could not place document object");
}

void preparePair(ViewerSession& session) {
    auto& doc = session.document();
    auto& scene = session.scene();
    auto& history = doc.history();
    const auto& roots = scene.getRootChildren();
    require(session.sceneEntry().kind == ViewerSceneKind::Character && roots.size() == 4 &&
        roots[0]->getMeshes().size() == 1 && roots[1]->getLight() &&
        roots[2]->getId() == doc.modelInstanceNode(session.sceneEntry().presetModelId), "Expected two actors");
    auto& floor = *roots[0];
    auto& lamp = *roots[1];
    auto& left = *roots[2];
    auto& right = *roots[3];
    auto& a = actorMesh(scene, left.getId());
    auto& b = actorMesh(scene, right.getId());
    require(a.geometryAsset() && a.geometryAsset() == b.geometryAsset() &&
        a.effectiveMaterialAsset() == b.effectiveMaterialAsset(), "Dropped instances were not shared");
    // 来源材质的透明配置会隐藏第二个角色。共享修改同时验证两个实例仍从同一份基础材质继承。
    const auto shared = MaterialTarget::capture(scene, b, MaterialScope::Shared);
    require(shared && editMaterial(history, scene, *shared, {{"alphaMode", MaterialAlphaMode::Opaque},
        {"opacity", 1.f}, {"roughness", .375f}}), "Shared actor edit failed");
    const auto* player = scene.modelPlayback(left.getId());
    require(player && scene.modelPlayback(right.getId()), "Missing actor players");
    auto state = player->state();
    state.sample.first = ModelClipSample{0, .75};
    state.rate = .5;
    require(editPlayback(history, scene, right.getId(), state), "Could not bind the second actor");
    place(doc, left, -1.f);
    place(doc, right, 1.f);
    const auto group = doc.createGroup("双人展台");
    require(group != 0, "Could not create actor group");
    place(doc, *scene.findNode(group), .5f);
    // 文档顶层的父 ID 为零，场景树中的实际父指针指向场景根。
    const auto* initialParent = floor.getParent();
    require(doc.reparent({left.getId(), right.getId()}, group, ProjectDocument::Keep::World),
        "Could not reparent pair");
    require(history.undo(scene) && left.getParent() == initialParent && right.getParent() == initialParent &&
        roots[2].get() == &left && roots[3].get() == &right && history.redo(scene),
        "Could not replay grouped reparent");
    auto& ground = *floor.getMeshes().front();
    require(setMeshMaterial(history, scene, ground, b.effectiveMaterialAsset()) && history.undo(scene) &&
        !ground.hasMaterialBindingOverride() && history.redo(scene) && doc.transforms().setVisible(floor, false),
        "Could not rebind or hide the floor");
    const auto before = LightingState::capture(lamp);
    auto changed = before;
    changed.light->intensity = 3.5f;
    require(doc.lighting().edit(lamp.getId(), before, changed), "Directional light edit failed");
    auto& cameras = doc.cameras();
    const auto original = cameras.active();
    session.camera().setPosition(session.camera().position() + glm::vec3(.23f, 0, 0));
    session.camera().setVerticalFov(42.f);
    require(cameras.add(), "Could not capture pair view");
    const auto pair = cameras.active();
    require(cameras.select(original) && history.undo(scene) && cameras.active() == pair &&
        history.redo(scene) && cameras.active() == original && cameras.select(pair), "View switch failed");
}

void paintLeft(ViewerSession& session) {
    auto& doc = session.document();
    auto& scene = session.scene();
    auto& a = actorMesh(scene, doc.modelInstanceNode(session.sceneEntry().presetModelId));
    const auto local = MaterialTarget::capture(scene, a, MaterialScope::Instance);
    auto& history = doc.history();
    require(local && editMaterial(history, scene, *local, {{"baseColor", glm::vec3(1.f, .01f, .01f)},
        {"map.baseColor", MaterialTexture{}}, {"emissive", glm::vec3(.75f, .003f, .003f)}}) &&
        history.undo(scene) && history.redo(scene), "Instance paint failed");
}

// 从记录中按持久 ID 反查新场景。组与模型使用同一对象表，运行时节点编号不应跨场景比较。
void verifyPair(ViewerSession& session, const std::filesystem::path& path) {
    auto& doc = session.document();
    auto& scene = session.scene();
    std::ifstream in(path, std::ios::binary);
    std::string version, preset, first, second, tag, group, label, uri, source;
    int count, flip;
    require((in >> version >> std::quoted(preset) >> count >> first >> std::quoted(uri) >> std::quoted(source) >> flip >>
        second >> std::quoted(uri) >> std::quoted(source) >> flip >> tag >> group >> std::quoted(label)) &&
        version == "render-project-v4" && count == 3 && tag == "group" && label == "双人展台" &&
        session.sceneEntry().kind == ViewerSceneKind::Character && first == session.sceneEntry().presetModelId &&
        uri == session.sceneEntry().modelPath, "Wrong pair identities");
    auto* left = scene.findNode(doc.modelInstanceNode(first));
    auto* right = scene.findNode(doc.modelInstanceNode(second));
    auto* parent = scene.findNode(doc.modelInstanceNode(group));
    const auto& roots = scene.getRootChildren();
    require(left && right && parent && roots.size() == 3 && parent->getChildren().size() == 2 &&
        parent->getChildren()[0].get() == left && parent->getChildren()[1].get() == right &&
        left->getParent() == parent && right->getParent() == parent, "Lost pair order");
    // 两个角色原始平移为零，改父前 X 各为 -1、+1。新父 X=0.5，故编辑 X 必须为 -1.5、0.5。
    scene.updateWorldTransforms();
    float error = 0.f;
    const auto verifyX = [&](SceneNode& node, float x) {
        const auto& transform = node.getTransform();
        const auto world = transform.worldMatrix()[3];
        require(std::isfinite(world.x) && transform.localPosition().x == x - .5f && scene.visibleWorldBounds(node).isValid(),
            "Invalid actor transform or hidden geometry");
        error = (std::max)(error, std::abs(world.x - x));
    };
    verifyX(*left, -1.f);
    verifyX(*right, 1.f);
    auto& a = actorMesh(scene, left->getId());
    auto& b = actorMesh(scene, right->getId());
    const auto leftMaterial = a.resolvedMaterial(), rightMaterial = b.resolvedMaterial();
    require(error < .00001f && a.geometryAsset() && a.geometryAsset() == b.geometryAsset() &&
        a.effectiveMaterialAsset() == b.effectiveMaterialAsset() && !leftMaterial.diffuseMap && rightMaterial.diffuseMap &&
        leftMaterial.emissiveColor.r == .75f && rightMaterial.emissiveColor.r != .75f &&
        leftMaterial.roughness == .375f && rightMaterial.roughness == .375f, "Lost actor shading or transforms");
    const auto* l = scene.modelPlayback(left->getId());
    const auto* r = scene.modelPlayback(right->getId());
    require(l && r && l != r && l->state().sample.first && r->state().sample.first &&
        l->state().sample.first->seconds == .5 && r->state().sample.first->seconds == .75 &&
        r->state().rate == .5 && !r->state().playing && !l->state().playing, "Lost independent players");
    require(!roots[0]->isVisibleSelf() && roots[0]->getMeshes().size() == 1 &&
        roots[0]->getMeshes().front()->hasMaterialBindingOverride() &&
        roots[0]->getMeshes().front()->effectiveMaterialAsset() == b.effectiveMaterialAsset() &&
        roots[1]->getLight() && LightingState::capture(*roots[1]).light->intensity == 3.5f &&
        doc.cameras().views().size() == 2 && doc.cameras().active() == doc.cameras().views().back().id &&
        session.camera().verticalFov() == 42.f && !doc.hasUnsavedChanges(), "Lost floor, light, view or save point");
    Logger::Info("Document pair ids=" + first + "," + second + ", group=" + group + ", camera=" + doc.cameras().active() +
        ", world X max error=" + std::to_string(error) + ", shared mesh and material, time=0.50/0.75");
}
}

void ViewerLightingReplay::replayDocument(ViewerSession& session, std::optional<ProjectAction>& action, unsigned step) {
    const auto live = session.scene().getInstanceId();
    const auto target = output_ / "pair.renderproj";
    const auto upgraded = output_ / "upgraded.renderproj";
    switch (step) {
    case 0: action = ProjectAction{ProjectActionKind::Open, live, (output_ / "model.renderproj").u8string()}; break;
    case 3: preparePair(session); break;
    case 6: capture_ = "pair-before"; break;
    case 7: paintLeft(session); break;
    case 10:
        generation_ = live;
        action = ProjectAction{ProjectActionKind::Save, live, target.u8string()};
        break;
    case 12:
        verifyPair(session, target);
        capture_ = "pair-edited";
        action = ProjectAction{ProjectActionKind::Open, live, target.u8string()};
        break;
    case 16:
        require(live != generation_ && !session.document().history().canUndo(), "Pair retained the old history");
        verifyPair(session, target);
        capture_ = "pair-reopened";
        break;
    case 17: action = ProjectAction{ProjectActionKind::Open, live, legacyProject_.u8string()}; break;
    case 20: {
        auto& doc = session.document();
        const auto& roots = session.scene().getRootChildren();
        require(session.sceneEntry().kind == ViewerSceneKind::LightShaft && roots.size() == 5 &&
            roots[0]->getLight() && roots[1]->getFogMedium() && !doc.hasUnsavedChanges() &&
            !doc.history().canUndo() && !doc.restoredNodeState(), "Legacy shaft did not migrate");
        capture_ = "legacy-on";
        generation_ = live;
        const auto spot = LightingState::capture(*roots[0]);
        const auto mist = LightingState::capture(*roots[1]);
        require(spot.light->enabled && spot.light->intensity == 22.f &&
            std::abs(mist.fog->extinction - .13f) < .00001f, "Legacy lighting duplicated or reset");
        auto next = spot;
        next.light->enabled = false;
        require(doc.lighting().edit(roots[0]->getId(), spot, next), "Could not turn off legacy light");
        next = mist;
        next.fog->extinction = .08f;
        require(doc.lighting().edit(roots[1]->getId(), mist, next), "Could not change legacy fog");
        auto& blocker = *roots[3];
        auto value = NodeTransform(blocker);
        const auto x = value.position.x;
        value.position.x += .5f;
        require(x == -.86f && doc.transforms().previewLocal({blocker.getId()}, value) &&
            doc.transforms().finish(true) && doc.history().undo(session.scene()) &&
            blocker.getTransform().localPosition().x == x && doc.history().redo(session.scene()),
            "Legacy ordinary transform did not undo");
        break;
    }
    case 24:
        capture_ = "legacy-off";
        action = ProjectAction{ProjectActionKind::Save, live, upgraded.u8string()};
        break;
    case 26:
        require(!session.document().hasUnsavedChanges(), "Legacy project upgrade failed");
        action = ProjectAction{ProjectActionKind::Open, live, upgraded.u8string()};
        break;
    case 30: {
        const auto& roots = session.scene().getRootChildren();
        require(live != generation_ && roots.size() == 5 && roots[0]->getLight() && !roots[0]->getLight()->enabled &&
            roots[1]->getFogMedium() && roots[1]->getFogMedium()->extinction == .08f &&
            std::abs(roots[3]->getTransform().localPosition().x + .36f) < .00001f &&
            session.document().restoredNodeState() && !session.document().hasUnsavedChanges() &&
            !session.document().history().canUndo(), "Upgraded project did not preserve legacy edits");
        capture_ = "legacy-reopened";
        Logger::Info("Legacy v3 to v4: roots=5, spot off, extinction=0.08, blocker x=-0.36, history clean");
        break;
    }
    }
}

}
