#include "model_playback_fixture.h"

#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Renderer/DeformationDraw.h>
#include <Engine/Renderer/SceneExtraction.h>
#include <Engine/Scene/Scene.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace model_playback_tests {
using namespace realtimerenderingengine;

static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

static void verifyPlaybackBlendEndpoints(Scene& scene, SceneNode::Id root, const SceneNode& joint) {
    const auto state = [&](float blend, bool looping, ModelClipSample first, ModelClipSample second) {
        require(scene.setModelPlayback(root, {{first, second, blend}, 1., true, looping}),
            "could not configure the blend boundary fixture");
    };
    const auto current = [&]() -> const ModelPlaybackState& { return scene.modelPlayback(root)->state(); };

    for (const auto blend : {0.f, 1.f}) {
        const bool selectsFirst = blend == 0.f;
        state(blend, false, {1, selectsFirst ? .875 : .25}, {1, selectsFirst ? .25 : .875});
        require(scene.advanceModelPlaybacks(.25) == 1 && !current().playing &&
            current().sample.first->seconds == (selectsFirst ? 1. : .25) &&
            current().sample.second->seconds == (selectsFirst ? .25 : 1.),
            "non-contributing clip prevented stopping at the selected last key");

        state(blend, true, {1, selectsFirst ? .25 : .875}, {1, selectsFirst ? .875 : .25});
        const auto generation = joint.motionGeneration();
        require(scene.advanceModelPlaybacks(.25) == 1 && current().playing && joint.motionGeneration() == generation &&
            current().sample.first->seconds == (selectsFirst ? .5 : .875) &&
            current().sample.second->seconds == (selectsFirst ? .875 : .5),
            "non-contributing clip invalidated history during continuous visible playback");
        auto hiddenSeek = current();
        auto& inactive = selectsFirst ? hiddenSeek.sample.second : hiddenSeek.sample.first;
        inactive->seconds = .125;
        const auto pose = scene.modelPlayback(root)->pose();
        require(scene.setModelPlayback(root, hiddenSeek) && scene.modelPlayback(root)->pose() == pose &&
            joint.motionGeneration() == generation, "seeking a non-contributing clip invalidated the current pose");
    }

    state(.5f, false, {1, .875}, {2, .25});
    require(scene.advanceModelPlaybacks(.25) == 1 && current().playing &&
        current().sample.first->seconds == 1. && current().sample.second->seconds == .5 &&
        scene.advanceModelPlaybacks(.75) == 1 && !current().playing && current().sample.second->seconds == 1.25,
        "two contributing clips did not continue until both timelines reached their end");
    state(.5f, true, {1, .25}, {1, .875});
    const auto generation = joint.motionGeneration();
    require(scene.advanceModelPlaybacks(.25) == 1 && current().sample.first->seconds == .5 &&
        current().sample.second->seconds == .125 && joint.motionGeneration() != generation,
        "the second contributing clip looped without invalidating the prior mixed pose");
}

void verifyAuthoredRootPalette(RenderContext& context) {
    namespace fs = std::filesystem;
    const auto source = fs::path("tests/fixtures/two_joints_morph.gltf");
    std::ifstream input(source);
    std::string json{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    const std::string root = "\"name\": \"Model\",";
    const auto start = json.find(root);
    require(start != std::string::npos, "could not locate the deformation source root");
    json.insert(start + root.size(), "\n      \"translation\": [100000000, 0, 0],");
    fs::create_directories("logs/material-regression");
    const auto fixture = fs::path("logs/material-regression/root-palette.gltf");
    std::ofstream(fixture) << json;
    AssetManager assets(context, ".");
    const auto model = assets.loadModelAsset(fixture.generic_string());
    Scene scene("authored root palette");
    require(model && model->root->localTransform[3].x == 1e8f && scene.attachModel(*model, scene.getInstanceId()),
        "could not attach the glTF fixture with a distant authored root");
    const auto id = scene.getRootChildren().front()->getId();
    const auto meshIndex = model->animations.at(0).tracks.at(1).node;
    const auto* node = scene.findModelNode(id, meshIndex);
    require(node, "could not resolve the distant root mesh node");
    const auto paletteX = [&]() {
        const auto frame = extractRenderFrameInput(scene);
        const auto draw = std::find_if(frame.instances.begin(), frame.instances.end(), [&](const auto& entry) {
            return entry.key && entry.key->node == node->getId();
        });
        require(draw != frame.instances.end() && draw->deformation && draw->deformation->pose,
            "distant root palette was missing from the scene frame");
        return draw->deformation->pose->joints.at(0)[3].x;
    };
    const auto rest = paletteX();
    ModelPlaybackState state;
    state.sample.first = ModelClipSample{0, 1.};
    require(scene.setModelPlayback(id, state), "could not select the translated joint key");
    const auto posed = paletteX();
    // 同一个源根偏移不应改变网格 T3 与关节 T4、T5 的相对位移。
    std::cout << "Authored root T(100000000) palette: rest " << rest << ", posed " << posed << '\n';
    require(rest == 0.f && posed == 1.f, "rounding the authored root lost relative joint motion");
}

// 以像素为单位读回发光轮廓的水平质心，验证最终蒙皮绘制也继承放置矩阵。
void verifySharedSkinExtraction(RenderContext& context) {
    AssetManager assets(context, ".");
    const auto model = assets.loadModelAsset("resources/objects/windtide/townsfolk/Warden.glb");
    Scene scene("Shared skin extraction");
    require(model && scene.attachModel(*model, scene.getInstanceId()) && scene.attachModel(*model, scene.getInstanceId()),
        "could not load two multi-part guards");
    ModelPlaybackState state;
    state.sample.first = ModelClipSample{0, .37};
    require(scene.setModelPlayback(scene.getRootChildren()[1]->getId(), state), "could not offset second guard");
    const auto carriers = scene.getMeshNodes();
    require(carriers.size() >= 6, "expected separately attached guard parts");
    // 修改其中一件装备的局部坐标。逐槽独立求姿不经过帧内缓存，作为批量提取的参考。
    carriers[1]->getTransform().setLocalPosition({.2f, 0.f, 0.f});
    const auto frame = extractRenderFrameInput(scene);
    require(frame.instances.size() == carriers.size(), "missing guard parts");
    for (const auto& item : frame.instances) {
        const auto* node = scene.findNode(item.key->node);
        const auto& mesh = *node->findMesh(item.key->submesh);
        const auto expected = scene.modelMeshPose(*node, mesh);
        require(expected && !expected->joints.empty() && item.deformation && item.deformation->pose &&
            item.deformation->pose->joints == expected->joints, "shared palette used another placement or actor");
    }
}

void verifyModelPlayback(RenderContext& context) {
    AssetManager assets(context, ".");
    const auto model = assets.loadModelAsset("tests/fixtures/two_joints_morph.gltf");
    Scene scene("model playback");
    require(model && scene.attachModel(*model, scene.getInstanceId()) && scene.attachModel(*model, scene.getInstanceId()),
        "could not attach two imported animation instances");
    auto& a = *scene.getRootChildren()[0];
    auto& b = *scene.getRootChildren()[1];
    const auto left = a.getId();
    const auto right = b.getId();
    a.getTransform().setLocalPosition({10.f, 0.f, 0.f});
    b.getTransform().setLocalPosition({20.f, 0.f, 0.f});
    const auto jointIndex = model->animations.at(1).tracks.at(0).node;
    auto* jointA = scene.findModelNode(left, jointIndex);
    auto* jointB = scene.findModelNode(right, jointIndex);
    require(jointA && jointB && jointA != jointB, "independent scene nodes were not instantiated");
    const auto* playbackA = scene.modelPlayback(jointA->getId());
    const auto* playbackB = scene.modelPlayback(jointB->getId());
    require(playbackA && playbackB && &playbackA->asset() == &playbackB->asset() &&
        scene.modelPlaybackRootId(jointA->getId()) == left && scene.modelPlaybackRootId(jointB->getId()) == right,
        "instance nodes could not resolve their own playback and shared source");
    const auto meshIndex = model->animations.at(0).tracks.at(1).node;
    const auto* meshNodeA = scene.findModelNode(left, meshIndex);
    const auto* meshNodeB = scene.findModelNode(right, meshIndex);
    require(meshNodeA && meshNodeB && !meshNodeA->getMeshes().empty() && !meshNodeB->getMeshes().empty(),
        "animated mesh nodes did not retain their uploaded geometry slots");
    const auto& meshA = *meshNodeA->getMeshes().front();
    const auto& meshB = *meshNodeB->getMeshes().front();
    require(meshA.geometryAsset()->resource && meshA.geometryAsset()->resource == meshB.geometryAsset()->resource, "animation instances duplicated their source geometry");

    ModelPlaybackState first;
    first.sample.first = ModelClipSample{1, 0.};
    first.playing = true;
    auto second = first;
    second.looping = false;
    second.sample.first->seconds = .5;
    require(scene.setModelPlayback(left, first) && scene.setModelPlayback(right, second), "could not select source clips");
    require(scene.advanceModelPlaybacks(.25) == 2, "animation instances did not both advance");
    const auto frame = extractRenderFrameInput(scene);
    // 局部 X 各为 1.25 和 1.75，加各自父级 3 及实例放置 10 或 20。
    require(jointA->getTransform().worldMatrix()[3].x == 14.25f && jointB->getTransform().worldMatrix()[3].x == 24.75f &&
        frame.instances.size() == 6, "per-instance time or composed world transform was shared or misplaced");
    const auto snapshot = [&](const SceneNode& posed) {
        return std::find_if(frame.instances.begin(), frame.instances.end(), [&](const auto& draw) {
            return draw.key && draw.key->node == posed.getId();
        });
    };
    const auto frameA = snapshot(*meshNodeA);
    const auto frameB = snapshot(*meshNodeB);
    require(frameA != frame.instances.end() && frameB != frame.instances.end() &&
        frameA->deformation && frameB->deformation && frameA->deformation->pose && frameB->deformation->pose,
        "frame extraction lost the imported instance deformation");
    const auto& poseA = *frameA->deformation->pose;
    const auto& poseB = *frameB->deformation->pose;
    // 网格局部关节位移为 -0.75 与 -0.25。顶点 3 有 X=5 的 morph 增量，初始权重 0.25。
    require(poseA.joints.at(1)[3].x == -.75f && poseB.joints.at(1)[3].x == -.25f &&
        deformMeshVertex(*frameA->deformation->geometry, poseA, 3).value().position.x == 2.5f &&
        deformMeshVertex(*frameB->deformation->geometry, poseB, 3).value().position.x == 3.f,
        "per-instance frame snapshot used the wrong inverse mesh pose or geometry source");
    {
        // 第一个面使用关节 0，第二个面使用 1 和 0。容量为 2 时应在第三个面前换批。
        MeshAsset split;
        auto skin = std::make_shared<MeshDeformation>();
        skin->joints.resize(3);
        split.deformation = skin;
        split.vertices.resize(3);
        for (std::uint16_t i = 0; i < 3; ++i) {
            split.vertices[i].joints[0] = i;
            split.vertices[i].weights[0] = 255;
        }
        split.indices = {0, 0, 0, 1, 0, 1, 2, 1, 2};
        const auto groups = splitSkinTriangles(split, {0, 9}, 2);
        require(groups && groups->size() == 2 &&
            groups->front().sourceJoints == std::vector<std::uint16_t>{0, 1} &&
            groups->back().sourceJoints == std::vector<std::uint16_t>{1, 2} &&
            groups->back().sourceFaces == std::vector<std::uint32_t>{2} &&
            !splitSkinTriangles(split, {3, 3}, 1), "skin batch did not retry the full triangle on overflow");
    }
    {
        // 回到中性表情的首帧还有前一帧位移，此后才可以省去形变顶点流。
        auto neutral = *frameA->deformation;
        neutral.pose->morphWeights.at(0) = 0.f;
        const MeshRange range{0, static_cast<std::uint32_t>(neutral.geometry->indices.size())};
        const auto transition = prepareDeformationDraw(context, neutral, range, frameA->deformation.get());
        const auto rest = prepareDeformationDraw(context, neutral, range, &neutral);
        require(transition && transition->morph && transition->hasPreviousPose && transition->batches.at(0).geometry &&
            rest && !rest->morph && rest->hasPreviousPose && !rest->batches.at(0).geometry &&
            rest->batches.at(0).joints == poseA.joints, "morph transition lost history or rebuilt neutral geometry");
    }
    // 放置到远处以后，世界 float32 坐标无法表达 0.75 的相对位移，网格局部调色板仍须保持精度。
    a.getTransform().setLocalPosition({1e8f, 0.f, 0.f});
    const auto distantFrame = extractRenderFrameInput(scene);
    const auto distant = std::find_if(distantFrame.instances.begin(), distantFrame.instances.end(), [&](const auto& draw) {
        return draw.key && draw.key->node == meshNodeA->getId();
    });
    require(distant != distantFrame.instances.end() && distant->deformation && distant->deformation->pose &&
        distant->deformation->pose->joints.at(1)[3].x == -.75f,
        "instance placement changed the mesh-local joint palette");
    a.getTransform().setLocalPosition({10.f, 0.f, 0.f});
    const auto retained = scene.modelPlayback(left)->pose();
    first = scene.modelPlayback(left)->state();
    first.playing = false;
    first.rate = 2.;
    require(scene.setModelPlayback(left, first) && scene.modelPlayback(left)->pose() == retained,
        "pausing resampled the current pose");
    require(scene.advanceModelPlaybacks(.5) == 1 && !scene.modelPlayback(right)->state().playing &&
        scene.modelPlayback(right)->state().sample.first->seconds == 1. &&
        scene.modelPlayback(left)->state().sample.first->seconds == .25,
        "paused instance moved or non-looping playback skipped its last key");
    require(scene.stepModelPlayback(left, .125) && scene.modelPlayback(left)->state().sample.first->seconds == .5 &&
        !scene.modelPlayback(left)->state().playing && retained->nodes[jointIndex].local[3].x == 1.25f,
        "single step, playback speed or retained pose changed incorrectly");

    first = scene.modelPlayback(left)->state();
    first.sample.first->seconds = .875;
    first.rate = 1.;
    first.playing = true;
    const auto beforeSeek = jointA->motionGeneration();
    require(scene.setModelPlayback(left, first) && jointA->motionGeneration() != beforeSeek,
        "seeking did not invalidate old motion");
    const auto beforeWrap = jointA->motionGeneration();
    const auto beforeStep = playbackA->pose();
    const auto preview = playbackA->stepped(.25);
    require(preview && preview->sample.first->seconds == .125 && playbackA->state().sample.first->seconds == .875 &&
        playbackA->pose() == beforeStep && !playbackA->stepped(-1.) &&
        !playbackA->stepped(std::numeric_limits<double>::infinity()), "time preview changed the live playback");
    require(scene.advanceModelPlaybacks(.25) == 1 && scene.modelPlayback(left)->state().sample.first->seconds == .125 &&
        jointA->motionGeneration() != beforeWrap, "looping did not preserve elapsed time and mark the jump");

    // 第二片段独占混合权重，倒放越过零时只回绕第二条时间轴。
    first.rate = -1.;
    first.sample = {ModelClipSample{0, .5}, ModelClipSample{1, .125}, 1.f};
    require(scene.setModelPlayback(left, first), "could not prepare reverse playback");
    const auto reverse = playbackA->stepped(.25);
    const auto beforeReverse = jointA->motionGeneration();
    require(reverse && reverse->sample.first->seconds == .5 && reverse->sample.second->seconds == .875 &&
        scene.stepModelPlayback(left, .25) && playbackA->state().sample.first->seconds == .5 &&
        playbackA->state().sample.second->seconds == .875 && jointA->motionGeneration() != beforeReverse,
        "reverse step disagreed with the time preview");

    first.rate = 1.;
    first.sample = {ModelClipSample{0, .5}, ModelClipSample{1, .5}, .5f};
    first.playing = false;
    require(scene.setModelPlayback(left, first), "could not blend local clips on the instance");
    const auto mixed = scene.modelPlayback(left)->pose();
    require(mixed->nodes[meshIndex].morphWeights.at(0).at(0) == .375f &&
        poseA.morphWeights.at(0) == .25f && poseA.joints.at(1)[3].x == -.75f &&
        jointA->getTransform().getLocalMatrix()[3].x == 1.75f && jointB->getTransform().getLocalMatrix()[3].x == 2.f,
        "clip blend was applied to the wrong pose or instance");
    auto bad = first;
    bad.sample.blend = 2.f;
    require(!scene.setModelPlayback(left, bad) && !scene.stepModelPlayback(left, -.25) &&
        scene.modelPlayback(left)->pose() == mixed && scene.modelPlayback(left)->state().sample.blend == .5f,
        "rejected playback command updated pose or state");

    const auto jointParent = jointA->getParent();
    require(scene.reparent(jointA) && !scene.modelPlayback(jointA->getId()) && !scene.findModelNode(left, jointIndex) &&
        !scene.modelPlaybackRootId(jointA->getId()) &&
        jointA->getTransform().getLocalMatrix()[3].x == 2.f &&
        scene.reparent(jointA, jointParent) && scene.findModelNode(left, jointIndex) == jointA &&
        jointA->getTransform().getLocalMatrix()[3].x == 1.75f, "moved source node kept a stale animated overlay");
    auto detached = scene.detach(&a);
    Scene other("reattached model playback");
    require(detached && !scene.modelPlayback(left) && other.attach(std::move(detached)) &&
        other.modelPlayback(left)->pose() == mixed && other.findModelNode(left, jointIndex) == jointA &&
        jointA->getTransform().getLocalMatrix()[3].x == 1.75f, "moving an entire instance changed its playback state");
    // 挂接后只有新场景能推进该实例，冻结时连姿态快照也应保持。
    first.playing = true;
    require(other.setModelPlayback(left, first), "could not restart moved playback");
    const auto frozen = other.modelPlayback(left)->pose();
    require(scene.advanceModelPlaybacks(.1, right) == 0 && other.advanceModelPlaybacks(.1, left) == 0 &&
        other.modelPlayback(left)->pose() == frozen && other.advanceModelPlaybacks(.1) == 1 &&
        other.modelPlayback(left)->pose() != frozen, "playback index did not follow detached subtree");
    verifyPlaybackBlendEndpoints(scene, right, *jointB);
}

void verifyInstanceMorphOverride(RenderContext& context) {
    AssetManager assets(context, ".");
    const auto model = assets.loadModelAsset("tests/fixtures/two_joints_morph.gltf");
    Scene scene("instance morph override");
    require(model && scene.attachModel(*model, scene.getInstanceId()) && scene.attachModel(*model, scene.getInstanceId()),
        "could not instantiate the morph slider fixture");
    const auto left = scene.getRootChildren()[0]->getId();
    const auto right = scene.getRootChildren()[1]->getId();
    const auto index = model->animations.at(0).tracks.at(1).node;
    const auto* node = scene.findModelNode(left, index);
    require(node && !node->getMeshes().empty(), "could not find the imported morph target");
    const auto& mesh = *node->getMeshes().front();
    const auto binding = scene.modelMorphAttachment(node->getId(), mesh.slotId());
    require(binding && binding->node == index && binding->attachment == 0, "wrong slider attachment identity");

    ModelPlaybackState sample;
    sample.sample.first = ModelClipSample{0, .5};
    sample.looping = false;
    require(scene.setModelPlayback(left, sample) && scene.setModelPlayback(right, sample), "could not set initial morph keys");
    const ModelMorphKey key{binding->node, binding->attachment, 0};
    const auto weight = [&](SceneNode::Id root) {
        return scene.modelPlayback(root)->pose()->nodes[binding->node].morphWeights[binding->attachment][0];
    };
    require(weight(left) == .5f && weight(right) == .5f, "wrong initial clip weights");
    sample.morphOverrides[key] = -.125f;
    sample.playing = true;
    require(scene.setModelPlayback(left, sample) && weight(left) == -.125f && weight(right) == .5f &&
        scene.modelMeshPose(*node, mesh)->morphWeights[0] == -.125f, "manual morph was not isolated to its instance");
    require(scene.advanceModelPlaybacks(.25) == 1 && weight(left) == -.125f && weight(right) == .5f,
        "advancing the clip replaced the authored slider value");
    const auto previous = scene.modelPlayback(left)->pose();
    auto invalid = scene.modelPlayback(left)->state();
    invalid.morphOverrides[key] = std::numeric_limits<float>::quiet_NaN();
    require(!scene.setModelPlayback(left, invalid) && scene.modelPlayback(left)->pose() == previous,
        "invalid morph input changed the instance pose");
    sample = scene.modelPlayback(left)->state();
    sample.morphOverrides.clear();
    require(scene.setModelPlayback(left, sample) && weight(left) == .75f && weight(right) == .5f,
        "reset did not recover the current sampled clip weight");
}

}
