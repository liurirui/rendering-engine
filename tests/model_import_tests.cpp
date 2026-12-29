#include <Assets/ModelImporter.h>
#include <Scene/MeshPose.h>
#include <Scene/ModelPose.h>
#include "animation_accessors_fixture.h"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <chrono>
#include <limits>
#include <thread>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <glm/gtc/matrix_transform.hpp>

using namespace realtimerenderingengine;
namespace fs = std::filesystem;

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void verifyManifest() {
    AssetManifest manifest;
    const auto id = manifest.registerSource("models/./box.obj");
    require(!id.empty() && id == manifest.registerSource("models\\box.obj") &&
        manifest.registerSource("../outside.obj").empty(), "manifest alias or root mismatch");
    require(manifest.relocate(id, "models/new box.obj"), "move lost asset ID");
    const auto copy = manifest.registerSource("models/box.obj");
    require(!copy.empty() && copy != id && !manifest.relocate(copy, "models/new box.obj"), "copy ID collision");
    std::stringstream stream;
    AssetManifest migrated;
    require(manifest.save(stream) && migrated.load(stream) && migrated.source(id) == "models/new box.obj",
        "manifest migration lost identity");
    std::istringstream broken("assets-v1 1\ninvalid x");
    require(!migrated.load(broken) && migrated.source(copy) == "models/box.obj", "failed load corrupted manifest");
    for (const auto* path : {"C:/outside.obj", "a/../C:/outside.obj", "a/../D:local.obj", "./D:/x.obj"}) {
        require(manifest.registerSource(path).empty() && !manifest.relocate(id, path),
            "drive name survived manifest normalization");
        std::istringstream invalid(std::string("assets-v1 1\n") + id + " " + path);
        require(!migrated.load(invalid) && migrated.source(id) == "models/new box.obj",
            "invalid path replaced a valid manifest");
    }
    const auto original = subresourceKeys("model", "mesh", {"A","B"});
    const auto reordered = subresourceKeys("model", "mesh", {"B","A","C","C",""});
    require(original[0] == reordered[1] && original[1] == reordered[0] && reordered[2].empty() &&
        reordered[3].empty() && reordered[4].empty(), "ambiguous mesh matched by array index");
}

void verifyVersions() {
    // 旧调用方可以继续按原成员顺序聚合初始化缓存键和内容摘要。
    const ModelVersion legacy{"cache-key", 42};
    require(legacy.key == "cache-key" && legacy.content == 42, "legacy model version aggregate changed");

    const fs::path dir = "model-import-test";
    AssetManifest manifest;
    const auto id = manifest.registerSource("test.obj");
    const auto create = [](const fs::path& folder, char factor, char red) {
        fs::create_directories(folder);
        std::ofstream(folder / "test.obj") << "mtllib test.mtl\no Stable\nv 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl M\nf 1 2 3\n";
        std::ofstream(folder / "test.mtl") << "newmtl M\nKd 0." << factor << " 0 0\nmap_Kd test.ppm\n";
        std::ofstream(folder / "test.ppm", std::ios::binary) << "P6\n1 1\n255\n" << red << "ab";
    };
    const auto load = [&](const fs::path& folder) {
        auto data = importModelAsset(ModelSource{(folder / manifest.source(id)).generic_string(), id});
        require(data && data->model->version.dependencies.size() == 3, "missing OBJ, MTL or texture snapshot");
        return data->model->version;
    };
    create(dir, '5', 'a');
    // 三条线也有六个索引，不能把它们首尾拼成两个三角形。
    std::ofstream(dir / "lines.obj") << "v 0 0 0\nv 1 0 0\nv 0 1 0\nl 1 2\nl 2 3\nl 3 1\n";
    require(!importModelAsset((dir / "lines.obj").generic_string()), "lines imported as triangles");
    const auto original = load(dir);
    create(dir / "migrated", '5', 'a');
    const auto moved = load(dir / "migrated");
    require(original.key == moved.key && original.content == moved.content, "project root changed version");
    create(dir, '6', 'a');
    const auto material = load(dir);
    create(dir, '6', 'b');
    const auto texture = load(dir);
    require(original.content != material.content && material.content != texture.content &&
        original.key == texture.key, "same-length dependency edit missed");
}

void verifyPackedWeights() {
    const std::vector<JointInfluence> source{{7, 1}, {4, 2}, {2, 1}, {1, 1}, {3, 1}, {7, 1}};
    std::vector<JointInfluence> reordered = source;
    MeshVertex vertex{};
    for (std::size_t i = 0; i < source.size(); ++i) {
        auto input = reordered;
        packJointInfluences(vertex, input, 8);
        // 前四项归一化前为 2、2、1、1。第三、四项余量相同，由关节 ID 1 获得多出的 1。
        require(vertex.joints == std::array<std::uint16_t, 4>{4, 7, 1, 2} &&
            vertex.weights == std::array<std::uint8_t, 4>{85, 85, 43, 42}, "wrong packed skin influences");
        std::rotate(reordered.begin(), reordered.begin() + 1, reordered.end());
    }
    const std::vector<JointInfluence> equalRemainders{{0, .125}, {1, .125}, {2, .125}, {3, .375}, {4, .125}, {5, .125}};
    for (auto input : {equalRemainders, std::vector<JointInfluence>(equalRemainders.rbegin(), equalRemainders.rend())}) {
        packJointInfluences(vertex, input, 6);
        // 前四项精确份额为 127.5、42.5、42.5、42.5，两个余量由关节 0、1 获得。
        require(vertex.joints == std::array<std::uint16_t, 4>{3, 0, 1, 2} &&
            vertex.weights == std::array<std::uint8_t, 4>{127, 43, 43, 42}, "equal remainders lost joint ID order");
    }
    auto closeRemainders = equalRemainders;
    closeRemainders[2].weight = std::nextafter(.125f, 1.f);
    packJointInfluences(vertex, closeRemainders, 6);
    // 关节 2 的份额现在略大于 42.5，必须先于 0、1 分配一个余量。
    require(vertex.joints == std::array<std::uint16_t, 4>{3, 2, 0, 1} &&
        vertex.weights == std::array<std::uint8_t, 4>{127, 43, 43, 42}, "nearby distinct remainders were treated as a tie");
    const std::vector<JointInfluence> tiny{{0, .375f}, {1, .25f}, {2, .125f}, {3, std::ldexp(1.f, -60)}};
    for (auto input : {tiny, std::vector<JointInfluence>(tiny.rbegin(), tiny.rend())}) {
        packJointInfluences(vertex, input, 4);
        // 极小权重自身量化为零，仍会改变其余分量的余量大小关系。
        require(vertex.weights == std::array<std::uint8_t, 4>{127, 85, 43, 0}, "tiny weight lost in the denominator");
    }
    auto invalid = std::vector<JointInfluence>{{0, 0}, {1, -1}, {2, std::numeric_limits<float>::infinity()},
        {3, std::numeric_limits<float>::quiet_NaN()}, {8, 1}, {65536, 1}};
    packJointInfluences(vertex, invalid, 8);
    require(vertex.joints == std::array<std::uint16_t, 4>{} && vertex.weights == std::array<std::uint8_t, 4>{},
        "invalid or zero input retained a skin influence");
    auto extreme = std::vector<JointInfluence>{{3, (std::numeric_limits<float>::max)()},
        {3, (std::numeric_limits<float>::max)()}, {2, (std::numeric_limits<float>::max)()}, {65536, 1}};
    packJointInfluences(vertex, extreme, 65537);
    require(vertex.joints == std::array<std::uint16_t, 4>{3, 2, 0, 0} &&
        vertex.weights == std::array<std::uint8_t, 4>{170, 85, 0, 0}, "duplicate influence overflowed or truncated");
    // 浮点 1/2 略小于 UNorm8 的 128/255，共同尺度应保留差值和排序。
    auto mixed = std::vector<JointInfluence>{{2, .5f}, {7, 128.f, JointWeightEncoding::UNorm8}};
    packJointInfluences(vertex, mixed, 8);
    require(vertex.joints == std::array<std::uint16_t, 4>{7, 2, 0, 0} &&
        vertex.weights == std::array<std::uint8_t, 4>{128, 127, 0, 0}, "float and normalized integer weights used different scales");
}

void verifyMultipleGltfJointSets(const fs::path& fixtures) {
    const auto file = (fixtures / "multi_influence_skin.gltf").generic_string();
    const auto imported = importModelAsset(file);
    require(imported && imported->model->meshes.size() == 1, "glTF multiple joint sets did not import");
    const auto& mesh = *imported->model->meshes[0];
    require(mesh.hasSkin && mesh.deformation && mesh.deformation->joints.size() == 6 && mesh.vertices.size() == 3,
        "glTF source joint palette or geometry was lost");
    for (std::size_t i = 0; i < mesh.deformation->joints.size(); ++i) {
        const auto& joint = mesh.deformation->joints[i];
        require(imported->model->nodes.at(joint.node)->gltfNodeIndex == i + 2 && joint.inverseBind == glm::mat4(1),
            "glTF source palette order or default inverse bind changed");
    }
    // 顶点 0 的两个属性集合一共六项，顶点 1 的有效权重完全来自第二组。
    require(mesh.vertices[0].joints == std::array<std::uint16_t, 4>{3, 0, 1, 2} &&
        mesh.vertices[0].weights == std::array<std::uint8_t, 4>{127, 43, 43, 42} &&
        mesh.vertices[1].joints[0] == 5 && mesh.vertices[1].weights[0] == 255 &&
        mesh.vertices[2].joints[0] == 0 && mesh.vertices[2].weights[0] == 255,
        "source influence sets were truncated before packing");

    const auto bytes = readModelSnapshot(file);
    std::string unpaired(bytes.begin(), bytes.end());
    const auto start = unpaired.find("\"WEIGHTS_1\"");
    require(start != std::string::npos, "could not locate the secondary skin weight accessor");
    unpaired.replace(start, std::string("\"WEIGHTS_1\"").size(), "\"_OMITTED_WEIGHT_DATA\"");
    const auto missing = fs::path("model-import-test") / "unpaired_gltf_influences.gltf";
    std::ofstream output(missing, std::ios::binary);
    output << unpaired;
    output.close();
    require(bool(output), "could not write unpaired influence test fixture");
    require(!importModelAsset(missing.generic_string()), "unpaired glTF joint attributes silently loaded");

    const auto normalized = importModelAsset((fixtures / "normalized_influence_sets.gltf").generic_string());
    require(normalized && normalized->model->meshes.size() == 4, "normalized skin variants did not import");
    for (const auto& meshAsset : normalized->model->meshes) {
        require(meshAsset->hasSkin && meshAsset->deformation->joints.size() == 6 && meshAsset->vertices.size() == 3,
            "normalized variant lost source geometry or joint palette");
        // 源比例 99:33:33:33 在四项中带来相等余量，依关节号将余量补给 0、1。
        for (const auto& vertex : meshAsset->vertices)
            require(vertex.joints == std::array<std::uint16_t, 4>{0, 1, 2, 3} &&
                vertex.weights == std::array<std::uint8_t, 4>{128, 43, 42, 42},
                "normalization precision or influence set order changed the remainder ranking");
    }
}

void verifyGltfClips(const ModelAsset& model) {
    require(model.animations.size() == 4, "glTF animation clip count changed");
    const auto& example = model.animations[0];
    require(example.name == "Example" && example.durationSeconds == 1.0 && example.tracks.size() == 2,
        "glTF one-second clip lost its source timeline or channels");
    const auto& step = example.tracks[0];
    require(model.nodes.at(step.node)->gltfNodeIndex == 3 && step.property == AnimationProperty::Translation &&
        step.interpolation == AnimationInterpolation::Step && step.components == 3 &&
        step.seconds == std::vector<double>{0., 1.} && step.values == std::vector<float>{1, 0, 0, 2, 0, 0},
        "glTF STEP joint channel lost its source node, mode or keys");
    const auto& weights = example.tracks[1];
    require(model.nodes.at(weights.node)->gltfNodeIndex == 1 && weights.property == AnimationProperty::MorphWeights &&
        weights.interpolation == AnimationInterpolation::Linear && weights.components == 1 &&
        weights.seconds == std::vector<double>{0., 1.} && weights.values == std::vector<float>{0, 1},
        "glTF normalized weight channel lost its values or node");

    const auto& linear = model.animations[1].tracks.at(0);
    require(model.nodes.at(linear.node)->gltfNodeIndex == 5 && model.nodes.at(linear.node)->name == "SameJoint" &&
        linear.node != step.node && linear.interpolation == AnimationInterpolation::Linear &&
        linear.seconds == step.seconds && linear.values == step.values,
        "glTF default LINEAR track did not bind the other same-name joint");
    const auto& curve = model.animations[2];
    const auto& spline = curve.tracks.at(0);
    require(curve.name == "曲线" && curve.durationSeconds == 1.25 && spline.seconds == std::vector<double>{.25, 1.25} &&
        spline.property == AnimationProperty::Scale && spline.interpolation == AnimationInterpolation::CubicSpline &&
        spline.components == 3 && spline.values == std::vector<float>{0, 0, 0, 1, 1, 1, 2, 0, 0, -1, 0, 0, 2, 1, 1, 0, 0, 0},
        "glTF cubic keys lost tangents, source seconds or clip name");
    const auto& rotation = model.animations[3].tracks.at(0);
    require(rotation.property == AnimationProperty::Rotation && rotation.components == 4 &&
        model.nodes.at(rotation.node)->gltfNodeIndex == 5 &&
        rotation.values == std::vector<float>{0, 0, 0, 1, 0, 0, 0, -1}, "glTF signed normalized quaternion decoded incorrectly");
}

ModelNodeIndex sourceNodeAt(const ModelAsset& model, std::size_t sourceIndex) {
    const auto node = std::find_if(model.nodes.begin(), model.nodes.end(), [sourceIndex](const auto& entry) {
        return entry->gltfNodeIndex == sourceIndex;
    });
    require(node != model.nodes.end(), "pose fixture source node missing");
    return (*node)->index;
}

void verifyGltfPoses(const ModelAsset& model) {
    const auto a = sourceNodeAt(model, 3);
    const auto b = sourceNodeAt(model, 5);
    const auto mesh = sourceNodeAt(model, 1);
    const auto step = sampleModelPose(model, {ModelClipSample{0, .5}}).value();
    const auto linear = sampleModelPose(model, {ModelClipSample{1, .5}}).value();
    const auto mixed = sampleModelPose(model, {ModelClipSample{0, .5}, ModelClipSample{1, .5}, .5f}).value();
    // 两个同名关节分别求值。第一个关节的父节点仍偏移 3，第二个关节缺轨时 X 为 2。
    require(step.nodes[a].local[3].x == 1.f && step.nodes[a].model[3].x == 4.f &&
        linear.nodes[b].local[3].x == 1.5f && mixed.nodes[b].local[3].x == 1.75f &&
        step.nodes[mesh].morphWeights.at(0).at(0) == .5f && mixed.nodes[mesh].morphWeights.at(0).at(0) == .375f &&
        mixed.nodes[sourceNodeAt(model, 6)].morphWeights.at(0).at(0) == 0.f &&
        mixed.nodes[sourceNodeAt(model, 7)].morphWeights.at(0).at(0) == 1.f,
        "pose lost source interpolation, parent transform, rest weights or attachment overrides");

    const auto curve = sampleModelPose(model, {ModelClipSample{2, .75}}).value();
    const auto rotation = sampleModelPose(model, {ModelClipSample{3, .5}}).value();
    require(curve.nodes[a].local[0].x == 1.875f && glm::vec3(rotation.nodes[b].local[0]) == glm::vec3(1.f, 0.f, 0.f),
        "cubic scale or shortest rotation arc differs from authored samples");
}

void verifyOffsetPoses(const fs::path& fixtures) {
    const auto imported = importModelAsset((fixtures / "pose_source_seconds.gltf").generic_string());
    require(bool(imported), "offset pose fixture did not import");
    const auto& model = *imported->model;
    const auto a = sourceNodeAt(model, 3);
    const auto b = sourceNodeAt(model, 5);
    const auto mesh = sourceNodeAt(model, 1);
    const auto beginning = sampleModelPose(model, {ModelClipSample{0, 0.}}).value();
    const auto middle = sampleModelPose(model, {ModelClipSample{0, 1.25}}).value();
    const auto end = sampleModelPose(model, {ModelClipSample{0, 2.25}}).value();
    const auto linear = sampleModelPose(model, {ModelClipSample{1, 1.25}}).value();
    const auto linearEnd = sampleModelPose(model, {ModelClipSample{1, 2.25}}).value();
    const auto scale = sampleModelPose(model, {ModelClipSample{2, 1.25}}).value();
    // 键在 0.25 和 2.25 秒，不能把 1.25 秒当作从首键开始计时。
    require(model.animations[0].durationSeconds == 2.25 && model.animations[1].durationSeconds == 2.25 &&
        beginning.nodes[a].local[3].x == 1.f && beginning.nodes[mesh].morphWeights.at(0).at(0) == 0.f &&
        middle.nodes[a].local[3].x == 1.f && middle.nodes[mesh].morphWeights.at(0).at(0) == .5f &&
        end.nodes[a].local[3].x == 2.f && end.nodes[mesh].morphWeights.at(0).at(0) == 1.f &&
        linear.nodes[b].local[3].x == 1.5f && linearEnd.nodes[b].local[3].x == 2.f,
        "offset source seconds, STEP, LINEAR or last key sampled incorrectly");
    // 局部 X 缩放 -2，再绕 +Z 转 90° 得 (0,-2,0)。此时局部 Y 轴全零。
    require(glm::length(glm::vec3(linear.nodes[b].local[0]) - glm::vec3(0.f, -2.f, 0.f)) < 1e-6f &&
        glm::vec3(linear.nodes[b].local[1]) == glm::vec3(0.f),
        "translation replaced a signed or singular rest basis");
    require(glm::length(glm::vec3(scale.nodes[b].local[0]) - glm::vec3(0.f, 1.5f, 0.f)) < 1e-6f,
        "scale animation could not recover source rotation from a singular rest basis");
    const auto bytes = readModelSnapshot((fixtures / "pose_source_seconds.gltf").generic_string());
    std::string invalid(bytes.begin(), bytes.end());
    const auto node = invalid.find("\"name\": \"SecondJoint\"");
    const auto components = invalid.find("\"translation\"", node);
    const auto close = invalid.find("\n    }", components);
    require(node != std::string::npos && components != std::string::npos && close != std::string::npos,
        "could not locate the animated fixture node");
    invalid.replace(components, close - components, R"("matrix": [1,0,0,0, 0,1,0,0, 0,0,1,0, 2,0,0,1])");
    const auto path = fs::path("model-import-test") / "animated_matrix.gltf";
    std::ofstream(path) << invalid;
    require(!importModelAsset(path.generic_string()), "glTF animated matrix node silently lost source TRS semantics");
}

void verifyPoseKeyLimits() {
    ModelAsset model;
    auto node = std::make_shared<ModelNodeAsset>();
    node->index = 0;
    node->localTransform[3].x = 7.f;
    model.nodes.push_back(node);
    ModelAnimationTrack tracks;
    tracks.node = 0;
    tracks.components = 3;
    tracks.interpolation = AnimationInterpolation::ImportedSamples;
    tracks.seconds = {1., 1., 3., 3., 5.};
    tracks.values = {100, 0, 0, 2, 0, 0, 99, 0, 0, 6, 0, 0, 10, 0, 0};
    tracks.before = AnimationBoundary::Rest;
    tracks.after = AnimationBoundary::Extrapolate;
    model.animations.push_back({"重合键", 5., {tracks}});
    const auto x = [&model](double seconds) {
        return sampleModelPose(model, {ModelClipSample{0, seconds}}).value().nodes[0].local[3].x;
    };
    require(x(0.) == 7.f && x(1.) == 2.f && x(2.) == 4.f && x(3.) == 6.f && x(5.) == 10.f && x(6.) == 12.f,
        "duplicate key, extrapolation or rest boundary sampled incorrectly");
    auto& track = model.animations[0].tracks[0];
    track.before = track.after = AnimationBoundary::Repeat;
    require(x(0.) == 8.f && x(6.) == 4.f, "repeat did not use track start and duration");
    track.seconds = {1., 1.};
    track.values = {100, 0, 0, 2, 0, 0};
    require(x(0.) == 2.f && x(6.) == 2.f, "zero-length track sampled a zero interval");

    // 源旋转为 identity 和反号的 +90°。在 2 秒区间的中点，出切线还贡献 0.25 到 Z。
    track.property = AnimationProperty::Rotation;
    track.interpolation = AnimationInterpolation::CubicSpline;
    track.components = 4;
    track.seconds = {.25, 2.25};
    const auto halfSqrt2 = std::sqrt(.5f);
    track.values = {0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0,
        0, 0, 0, 0, 0, 0, -halfSqrt2, -halfSqrt2, 0, 0, 0, 0};
    const auto cubic = sampleModelPose(model, {ModelClipSample{0, 1.25}}).value();
    const double z = .25 - .5 * halfSqrt2;
    const double w = .5 - .5 * halfSqrt2;
    const glm::vec3 expected((w * w - z * z) / (w * w + z * z), 2. * w * z / (w * w + z * z), 0.);
    require(glm::length(glm::vec3(cubic.nodes[0].local[0]) - expected) < 1e-6f,
        "cubic rotation lost signed control data, duration or normalization");
    const auto endpointMix = sampleModelPose(model, {ModelClipSample{0, .25}, ModelClipSample{0, 2.25}, .5f}).value();
    require(glm::length(glm::vec3(endpointMix.nodes[0].local[0]) - glm::vec3(halfSqrt2, halfSqrt2, 0.f)) < 1e-6f,
        "local clip blend did not mix rotations along the normalized shortest arc");
    require(!sampleModelPose(model, {ModelClipSample{1, 0.}}) &&
        !sampleModelPose(model, {ModelClipSample{0, std::numeric_limits<double>::quiet_NaN()}}),
        "invalid pose sample request was accepted");
    // 分解旧来源的缺轨矩阵时，改变尺度不会掩盖剪切或零轴。
    node->localTransform[0] = glm::vec4(1e-8f, 0.f, 0.f, 0.f);
    node->localTransform[1] = glm::vec4(.25f, 1.f, 0.f, 0.f);
    require(!sampleModelPose(model, {ModelClipSample{0, .25}}), "sheared rest basis was treated as TRS");
    node->localTransform[0] = glm::vec4(0.f);
    node->localTransform[1] = glm::vec4(0.f, 1.f, 0.f, 0.f);
    require(!sampleModelPose(model, {ModelClipSample{0, .25}}), "singular rest basis was treated as TRS");
}

void verifyDeformationSpace() {
    const glm::dmat4 identity(1.);
    const auto move = [&identity](double x) { return glm::translate(identity, glm::dvec3(x, 0., 0.)); };
    const auto quarterTurn = glm::rotate(identity, glm::radians(90.), glm::dvec3(0., 0., 1.));
    const auto near = [](const glm::vec3& a, const glm::vec3& b) { return glm::length(a - b) < 1e-5f; };
    MeshAsset geometry;
    MeshVertex vertex{};
    vertex.position = {2.f, 0.f, 0.f};
    vertex.normal = {0.f, 0.f, 1.f};
    vertex.tangent = {1.f, 0.f, 0.f};
    vertex.bitangent = {0.f, 1.f, 0.f};
    vertex.joints[0] = 1;
    vertex.weights[0] = 255;
    geometry.vertices = {vertex};
    auto deformation = std::make_shared<MeshDeformation>();
    geometry.deformation = deformation;
    deformation->joints = {{0, glm::mat4(identity)}, {1, glm::mat4(move(-1.))}};
    MeshMorphTarget shape;
    shape.positionDeltas = {{1.f, 0.f, 0.f}};
    deformation->morphTargets = {shape};

    const auto bind = makeMeshPose(*deformation, identity, {identity, move(1.f)}, {0.f}).value();
    const auto rotated = makeMeshPose(*deformation, identity, {identity, move(1.f) * quarterTurn}, {0.f}).value();
    const auto shaped = makeMeshPose(*deformation, move(10.f), {move(10.f), move(11.f) * quarterTurn}, {1.f}).value();
    const auto world = [&move](glm::vec3 local, double meshX) { return glm::vec3(move(meshX) * glm::dvec4(local, 1.)); };
    require(near(deformMeshVertex(geometry, bind, 0).value().position, {2.f, 0.f, 0.f}) &&
        near(deformMeshVertex(geometry, rotated, 0).value().position, {1.f, 1.f, 0.f}) &&
        near(deformMeshVertex(geometry, shaped, 0).value().position, {1.f, 2.f, 0.f}) &&
        near(world(deformMeshVertex(geometry, shaped, 0).value().position, 10.f), {11.f, 2.f, 0.f}),
        "binding matrix, morph order or independent instance placement changed a known point");

    // 独立夹具。绑定网格和关节分别在 3 与 4；当前网格移动到 5，关节在 4 处转 +90°。
    const auto nonUnitBind = makeMeshPose(*deformation, move(3.f), {identity, move(4.f)}, {0.f}).value();
    const auto nonUnit = makeMeshPose(*deformation, move(5.f), {identity, move(4.f) * quarterTurn}, {0.f}).value();
    const auto nonUnitWorld = makeMeshPose(*deformation, move(15.f), {move(10.f), move(14.f) * quarterTurn}, {0.f}).value();
    require(near(world(deformMeshVertex(geometry, nonUnitBind, 0).value().position, 3.f), {5.f, 0.f, 0.f}) &&
        near(deformMeshVertex(geometry, nonUnit, 0).value().position, {-1.f, 1.f, 0.f}) &&
        near(world(deformMeshVertex(geometry, nonUnit, 0).value().position, 5.f), {4.f, 1.f, 0.f}) &&
        near(world(deformMeshVertex(geometry, nonUnitWorld, 0).value().position, 15.f), {14.f, 1.f, 0.f}),
        "non-unit mesh lost the current mesh-space inverse");

    geometry.vertices[0].weights[0] = 0;
    require(near(deformMeshVertex(geometry, shaped, 0).value().position, {3.f, 0.f, 0.f}),
        "zero joint weights changed the morphed vertex");

    // 独立法线夹具执行 u × v，缩放后的有向叉积为 (2,6,0)。
    const glm::vec3 u(0.f, 0.f, 1.f), v(1.f, -1.f, 0.f);
    vertex.normal = glm::normalize(glm::cross(u, v));
    vertex.tangent = u;
    vertex.bitangent = -glm::normalize(glm::cross(vertex.normal, u));
    vertex.joints[0] = 0;
    geometry.vertices[0] = vertex;
    deformation->joints = {{0, glm::mat4(identity)}};
    deformation->morphTargets.clear();
    const auto positive = makeMeshPose(*deformation, identity, {glm::scale(identity, {3.f, 1.f, 2.f})}, {}).value();
    const auto transformed = deformMeshVertex(geometry, positive, 0).value();
    require(near(transformed.normal, glm::vec3(1.f, 3.f, 0.f) / std::sqrt(10.f)) &&
        std::abs(glm::dot(transformed.normal, glm::vec3(3.f, -1.f, 0.f))) < 1e-5f &&
        std::abs(glm::dot(transformed.normal, transformed.tangent)) < 1e-5f &&
        glm::dot(glm::cross(transformed.normal, transformed.tangent), transformed.bitangent) < -.999f,
        "normal inverse transpose or reconstructed tangent handedness is wrong");
    const auto reflected = makeMeshPose(*deformation, identity, {glm::scale(identity, {-3.f, 1.f, 2.f})}, {}).value();
    const auto mirror = deformMeshVertex(geometry, reflected, 0).value();
    require(near(mirror.normal, glm::vec3(-1.f, 3.f, 0.f) / std::sqrt(10.f)) &&
        glm::dot(glm::cross(mirror.normal, mirror.tangent), mirror.bitangent) > .999f,
        "reflecting a joint lost the orientation of the morphed vertex basis");
    const auto singular = glm::scale(identity, {0.f, 1.f, 2.f});
    const auto flat = makeMeshPose(*deformation, identity, {singular}, {}).value();
    require(near(deformMeshVertex(geometry, flat, 0).value().normal, vertex.normal) &&
        !makeMeshPose(*deformation, singular, {identity}, {}),
        "singular joint normal fallback or invalid mesh inverse is wrong");
}

void verifyColladaClip(const fs::path& fixtures) {
    const auto file = (fixtures / "animated_node.dae").generic_string();
    const auto first = importModelAsset(file);
    const auto second = importModelAsset(file);
    require(first && second, "Collada animation fixture did not import");
    for (const auto* model : {first->model.get(), second->model.get()}) {
        require(model->root->localTransform[0].x == .01f && model->animations.size() == 1 &&
            model->version.projectSourceVersion == modelImporterVersion(), "Collada clip or source unit was lost");
        const auto& clip = model->animations[0];
        require(clip.durationSeconds == 2. && clip.tracks.size() == 3, "Collada clip duration or source TRS tracks changed");
        const auto& translation = clip.tracks[0];
        const auto& mover = *model->nodes.at(translation.node);
        // 两秒内局部 X 从 1 变为 3，父节点仍平移 2，根仍负责厘米到米的缩放。
        require(mover.name == "Mover" && model->nodes.at(mover.parentIndex)->localTransform[3].x == 2.f &&
            translation.property == AnimationProperty::Translation && translation.components == 3 &&
            translation.interpolation == AnimationInterpolation::ImportedSamples &&
            translation.seconds == std::vector<double>{0., 2.} && translation.values == std::vector<float>{1, 0, 0, 3, 0, 0},
            "Collada samples lost their local values, units or node identity");
        require(translation.before == AnimationBoundary::Rest && translation.after == AnimationBoundary::Rest,
            "Assimp default boundary no longer returns the node rest value");
        const auto mid = sampleModelPose(*model, {ModelClipSample{0, 1.}}).value();
        const auto after = sampleModelPose(*model, {ModelClipSample{0, 3.}}).value();
        // 中点局部 X 为 2，加上非关节父节点 2，末端再由模型根转为米。
        require(std::abs(mid.nodes[translation.node].model[3].x - .04f) < 1e-6f &&
            std::abs(after.nodes[translation.node].model[3].x - .03f) < 1e-6f,
            "imported sample or rest lost its non-joint ancestor and source units");
    }
}

void verifySmallColladaRestScale(const fs::path& fixtures) {
    const auto bytes = readModelSnapshot((fixtures / "animated_node.dae").generic_string());
    std::string source(bytes.begin(), bytes.end());
    const auto replace = [&source](std::string_view from, std::string_view to) {
        const auto offset = source.find(from);
        require(offset != std::string::npos, "could not locate the Collada rest scale fixture input");
        source.replace(offset, from.size(), to);
    };
    replace("count=\"2\">1 3</float_array>", "count=\"2\">0 90</float_array>");
    replace("Mover/location.X", "Mover/turn.ANGLE");
    replace("<translate sid=\"location\">1 0 0</translate>",
        "<rotate sid=\"turn\">0 0 1 0</rotate><scale>0.001 0.001 0.001</scale>");
    const auto path = fs::path("model-import-test") / "small_rest_scale.dae";
    std::ofstream(path) << source;
    const auto imported = importModelAsset(path.generic_string());
    require(imported && imported->model->animations.size() == 1, "small Collada scale fixture did not import");
    const auto& model = *imported->model;
    const auto node = model.animations[0].tracks.at(0).node;
    const auto end = sampleModelPose(model, {ModelClipSample{0, 2.}}).value();
    require(glm::length(glm::vec3(end.nodes[node].local[0]) - glm::vec3(0.f, .001f, 0.f)) < 1e-7f,
        "small Collada source key is not a positive quarter turn");
    const auto mixed = sampleModelPose(model, {{}, ModelClipSample{0, 2.}, .5f});
    require(bool(mixed), "finite small Collada rest scale was rejected during a missing-track blend");
    // 两端的缩放均为 0.001。静止朝向和 +90° 半权混合后仍保留原尺度。
    const auto axis = .001f / std::sqrt(2.f);
    require(glm::length(glm::vec3(mixed->nodes[node].local[0]) - glm::vec3(axis, axis, 0.f)) < 1e-7f,
        "missing-track rotation blend changed the rest scale or rotation direction");
}

void verifyNonUnitAnimationTickRate(const fs::path& fixtures) {
    const auto file = (fixtures / "animated_ticks.x").generic_string();
    const auto imported = importModelAsset(file);
    require(imported && imported->model->animations.size() == 1, "tick-rate animation fixture did not import");
    const auto& clip = imported->model->animations.front();
    const auto& track = clip.tracks.at(0);
    // 文件声明每秒 24 tick，位置键在 0 和 48 tick，秒制时长和末键均为 2。
    require(clip.durationSeconds == 2. && track.property == AnimationProperty::Translation &&
        track.seconds == std::vector<double>{0., 2.} && track.values == std::vector<float>{1, 0, 0, 3, 0, 0},
        "key and clip duration did not independently convert from source ticks");

    const auto bytes = readModelSnapshot(file);
    std::string missingRate(bytes.begin(), bytes.end());
    const std::string declaration = "AnimTicksPerSecond { 24; }";
    const auto start = missingRate.find(declaration);
    require(start != std::string::npos, "could not locate the authored tick rate");
    missingRate.erase(start, declaration.size());
    const auto unresolved = fs::path("model-import-test") / "unspecified-rate.x";
    std::ofstream output(unresolved, std::ios::binary);
    output << missingRate;
    output.close();
    require(bool(output), "could not write the missing tick-rate fixture");
    const auto staticAsset = importModelAsset(unresolved.generic_string());
    require(staticAsset && staticAsset->model->meshes.size() == 1 && staticAsset->model->animations.empty(),
        "unknown tick rate guessed a clip duration or prevented the base mesh from loading");

    const std::string source(bytes.begin(), bytes.end());
    const auto last = source.find("AnimationSet Move");
    require(last != std::string::npos, "could not locate the valid source clip");
    auto later = source.substr(last);
    later.replace(0, std::string("AnimationSet Move").size(), "AnimationSet Later");
    const auto mixed = unresolved.parent_path() / "mixed_animation_clips.x";
    std::ofstream mixture(mixed, std::ios::binary);
    // 坏片段先写入一个有效通道，再引用缺失节点，确保部分写入的片段也会整体撤回。
    mixture << source << R"(AnimationSet Broken {
  Animation { { Root } AnimationKey { 2; 1; 0;3;1.0,0.0,0.0;;; } }
  Animation { { MissingNode } AnimationKey { 2; 1; 0;3;1.0,0.0,0.0;;; } }
}
)" << later;
    mixture.close();
    require(bool(mixture), "could not write mixed animation clips fixture");
    const auto mixedAsset = importModelAsset(mixed.generic_string());
    require(mixedAsset && mixedAsset->model->meshes.size() == 1 && mixedAsset->model->animations.size() == 2 &&
        mixedAsset->model->animations[0].name == "Move" && mixedAsset->model->animations[0].durationSeconds == 2. &&
        mixedAsset->model->animations[1].name == "Later" && mixedAsset->model->animations[1].durationSeconds == 2.,
        "invalid clip affected shared geometry or another valid clip");
}

void verifyImportedDeformation(const fs::path& fixtures) {
    const auto file = (fixtures / "two_joints_morph.gltf").generic_string();
    const auto first = importModelAsset(file);
    const auto second = importModelAsset(file);
    require(first && second, "could not import the two-joint morph fixture");
    const auto& model = *first->model;
    verifyGltfClips(model);
    verifyGltfClips(*second->model);
    verifyGltfPoses(model);
    require(model.version.projectSourceVersion == modelImporterVersion() &&
        model.version.content == second->model->version.content && model.meshes.size() == 1,
        "deformed import version or mesh count differs on reload");
    const auto& mesh = *model.meshes.at(0);
    require(mesh.hasSkin && mesh.deformation && mesh.deformation->joints.size() == 2 &&
        mesh.deformation->morphTargets.size() == 1 && mesh.vertices.size() == 9 && mesh.indices.size() == 9,
        "deformation import dropped source vertices or attributes");
    const auto& bindingA = mesh.deformation->joints[0];
    const auto& bindingB = mesh.deformation->joints[1];
    const auto& jointA = *model.nodes.at(bindingA.node);
    const auto& jointB = *model.nodes.at(bindingB.node);
    const auto& parentA = *model.nodes.at(jointA.parentIndex);
    const auto& parentB = *model.nodes.at(jointB.parentIndex);
    require(jointA.name == "SameJoint" && jointB.name == "SameJoint" && jointA.gltfNodeIndex == 3 &&
        jointB.gltfNodeIndex == 5 && parentA.name == "Parent" && parentB.name == "Other" &&
        jointA.sourceNodePath != jointB.sourceNodePath && jointA.parentIndex < jointA.index &&
        jointB.parentIndex < jointB.index && parentA.localTransform[3].x == 3.f && jointA.localTransform[3].x == 1.f &&
        bindingA.inverseBind[3].x == -1.f && bindingB.inverseBind[3].x == -2.f,
        "same-name glTF joints lost source identity, hierarchy or inverse bind space");
    require(second->model->nodes.at(bindingA.node)->sourceNodePath == jointA.sourceNodePath &&
        second->model->nodes.at(bindingB.node)->sourceNodePath == jointB.sourceNodePath &&
        second->model->meshes.at(0)->vertices.at(3).joints == mesh.vertices.at(3).joints,
        "joint identity or weights changed after reload");

    // 三角形 0、2 有共用属性的顶点。三角形 1 的位置相同，关节及 morph 增量不同。
    require(mesh.vertices[0].position == mesh.vertices[3].position && mesh.vertices[0].position == mesh.vertices[6].position &&
        mesh.vertices[0].joints[0] == 0 && mesh.vertices[3].joints[0] == 1 && mesh.vertices[6].joints[0] == 0 &&
        mesh.vertices[0].weights[0] == 255 && mesh.vertices[3].weights[0] == 255 && mesh.vertices[6].weights[0] == 255 &&
        mesh.indices.at(6) == 6, "skin weights or source triangles lost vertex correspondence");
    const auto& morph = mesh.deformation->morphTargets[0];
    require(morph.defaultWeight == .25f && morph.positionDeltas.size() == 9 &&
        morph.positionDeltas[0] == glm::vec3(1, 0, 0) && morph.positionDeltas[3] == glm::vec3(5, 0, 0) &&
        morph.positionDeltas[6] == glm::vec3(1, 0, 0) && morph.normalDeltas.size() == 9 &&
        morph.normalDeltas[0] == glm::vec3(0, .25f, 0) && morph.tangentDeltas.size() == 9 &&
        morph.tangentDeltas[0] == glm::vec3(0, 0, .125f), "morph streams do not match source deltas");
    // 源顶点 Z 为 1024，增量小于这个基值的 float32 间隔。两次导入都必须保留源增量。
    const auto subUlp = std::ldexp(1.f, -16);
    require(mesh.vertices[7].position.z == 1024.f && morph.positionDeltas[7].z == subUlp &&
        second->model->meshes[0]->deformation->morphTargets[0].positionDeltas[7].z == subUlp,
        "glTF sub-ULP source delta did not survive both imports");
    for (const auto* imported : {first->model.get(), second->model.get()}) {
        const auto attachment = [&](std::size_t sourceIndex) -> const ModelNodeAsset& {
            const auto found = std::find_if(imported->nodes.begin(), imported->nodes.end(), [sourceIndex](const auto& node) {
                return node->gltfNodeIndex == sourceIndex;
            });
            require(found != imported->nodes.end() && (*found)->meshIndices == std::vector<std::size_t>{0},
                "morph attachment did not retain its shared mesh");
            return **found;
        };
        const auto& inherited = attachment(1).morphWeightOverrides;
        const auto& zero = attachment(6).morphWeightOverrides;
        const auto& one = attachment(7).morphWeightOverrides;
        require(!inherited && imported->meshes[0]->deformation->morphTargets[0].defaultWeight == .25f &&
            zero == std::vector<float>{0.f} && one == std::vector<float>{1.f},
            "shared glTF morph lost distinct node defaults or changed mesh inheritance");
    }

    const auto sourceBytes = readModelSnapshot(file);
    std::string conflicting(sourceBytes.begin(), sourceBytes.end());
    const auto rootChildren = conflicting.find(']', conflicting.find("\"children\""));
    require(rootChildren != std::string::npos, "could not locate fixture root children");
    conflicting.insert(rootChildren, ",8");
    const auto appendBefore = [&](const char* nextField, const char* entry) {
        const auto end = conflicting.rfind(']', conflicting.find(nextField));
        require(end != std::string::npos, "could not extend fixture array");
        conflicting.insert(end, entry);
    };
    // 两个节点复用一个源网格，但各自引用不同的蒙皮。旧库将它们折叠成一个 aiMesh。
    appendBefore("\"meshes\"", R"(,{"name":"other attachment","mesh":0,"skin":1})");
    appendBefore("\"animations\"", R"(,{"joints":[5,3],"inverseBindMatrices":9})");
    const auto conflict = fs::path("model-import-test") / "conflicting_skins.gltf";
    std::ofstream output(conflict, std::ios::binary);
    output << conflicting;
    output.close();
    require(bool(output), "could not write the conflicting-skins fixture");
    require(!importModelAsset(conflict.generic_string()), "incompatible skin attachments shared one imported binding");

    std::string unknownMode(sourceBytes.begin(), sourceBytes.end());
    const auto configured = unknownMode.find("\"STEP\"");
    require(configured != std::string::npos, "could not locate fixture STEP sampler");
    unknownMode.replace(configured, 6, "\"ELASTIC\"");
    const auto unsupported = conflict.parent_path() / "unsupported_interpolation.gltf";
    std::ofstream invalid(unsupported, std::ios::binary);
    invalid << unknownMode;
    invalid.close();
    require(bool(invalid), "could not write the unsupported-interpolation fixture");
    require(!importModelAsset(unsupported.generic_string()), "unknown glTF interpolation silently imported");
    for (const auto& path : animation_test::writeRejectedAccessors(conflict.parent_path(), file))
        require(!importModelAsset(path.generic_string()), "out-of-range or oversized glTF animation imported");
}

// 保留真实的 accessor 和缓冲布局，让随库 Assimp 自行生成匿名网格及 primitive 的名称。
void verifyImportedKeys(const fs::path& fixtures) {
    const auto bytes = readImageBytes((fixtures / "packed.gltf").string());
    std::string prefix(bytes.begin(), bytes.end());
    prefix.resize(prefix.find(R"("materials":)"));
    prefix += R"("materials":[{"name":"Packed"},{"name":"Other"}],"meshes":[)";
    const auto primitive = [](int material) {
        return R"({"attributes":{"POSITION":0},"indices":1,"material":)" + std::to_string(material) + "}";
    };
    const auto mesh = [&](int material, bool named) {
        const std::string name = named ? (material ? R"("name":"Right",)" : R"("name":"Left",)") : "";
        return "{" + name + R"("primitives":[)" + primitive(material) + "]}";
    };
    const auto path = fs::path("model-import-test") / "reorder.gltf";
    for (bool reverse : {false, true}) for (int mode = 0; mode < 3; ++mode) {
        std::string json = prefix;
        if (mode == 1) {
            json += R"({"name":"Named","primitives":[)" + primitive(reverse) + "," + primitive(!reverse) +
                R"(]}],"nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0})";
        } else {
            json += mesh(reverse, mode == 2) + "," + mesh(!reverse, mode == 2) +
                R"(],"nodes":[{"mesh":0},{"mesh":1}],"scenes":[{"nodes":[0,1]}],"scene":0})";
        }
        std::ofstream(path) << json;
        const auto data = importModelAsset(path.generic_string());
        require(data && data->model->meshes.size() == 2, "missing reordered primitives");
        const auto& model = *data->model;
        for (std::size_t i = 0; i < 2; ++i) {
            const auto& key = model.version.meshKeys.at(i);
            if (mode != 2) require(key.empty(), "generated Assimp index became a stable ID");
            else {
                const auto expected = model.meshes[i]->material->name == "Packed" ? "Left" : "Right";
                require(key == subresourceKeys(model.version.key, "mesh", {expected}).front(),
                    "named mesh key followed array index");
            }
        }
    }
}

void verifyUVs(const fs::path& fixtures) {
    const auto file = (fixtures / "two_uv.gltf").generic_string();
    for (bool flip : {true, false}) {
        auto data = importModelAsset(ModelSource{file, {}, {flip}});
        require(data && data->model->meshes.size() == 1, "missing two-UV fixture");
        const auto& mesh = *data->model->meshes.front();
        require(mesh.hasTexCoords && mesh.hasTexCoords1 && mesh.vertices.size() == 3, "UV sets lost during import");
        // Assimp 读取 glTF 时先翻转 V，默认导入选项再次翻转，两套坐标必须一致处理。
        for (const auto& vertex : mesh.vertices)
            require(vertex.texCoords == glm::vec2(.125f, flip ? .25f : .75f) &&
                vertex.texCoords1 == glm::vec2(.625f, flip ? .75f : .25f), "wrong UV set or orientation");
    }
}

void verifyTextureTransforms(const fs::path& fixtures) {
    const auto bytes = readImageBytes((fixtures / "uv_sampler.gltf").string());
    std::string json(bytes.begin(), bytes.end());
    json.insert(1, R"("extensionsUsed":["KHR_texture_transform"],)");
    const auto at = json.find(R"("texCoord": 1)");
    json.replace(at, std::string(R"("texCoord": 1)").size(), R"(
        "texCoord": 0, "extensions":{"KHR_texture_transform":{
            "texCoord":1, "scale":[-2,3], "rotation":1.57079632679, "offset":[0.25,0.5]}})");
    while (json.size() % 4) json.push_back(' ');
    const fs::path directory("model-import-test");
    const auto text = directory / "transform.gltf";
    const auto binary = directory / "transform.glb";
    const auto inlineData = directory / "inline.glb";
    std::ofstream(text, std::ios::binary) << json;
    {
        std::ofstream out(inlineData, std::ios::binary);
        const auto word = [&](unsigned value) {
            for (unsigned i = 0; i < 32; i += 8) out.put(static_cast<char>(value >> i));
        };
        out << "glTF";
        word(2);
        word(20 + static_cast<unsigned>(json.size()));
        word(static_cast<unsigned>(json.size()));
        out << "JSON" << json;
        out.close();
        out.open(binary, std::ios::binary);
        // 二进制容器把网格放在第一个 BIN 块，布局与 uv_sampler.gltf 的三个 accessor 一致。
        const float vertices[] = {-1,-1,0, 1,-1,0, 0,1,0, .125f,.25f, .125f,.25f, .125f,.25f,
            .625f,.75f, .625f,.75f, .625f,.75f};
        auto chunk = json;
        const auto uri = chunk.find("\"uri\"");
        chunk.erase(uri, chunk.find(',', chunk.find(',', uri) + 1) + 1 - uri);
        while (chunk.size() % 4) chunk.push_back(' ');
        out << "glTF";
        word(2);
        word(28 + static_cast<unsigned>(chunk.size() + sizeof(vertices)));
        word(static_cast<unsigned>(chunk.size()));
        out << "JSON" << chunk;
        word(sizeof(vertices));
        word(0x004e4942);
        out.write(reinterpret_cast<const char*>(vertices), sizeof(vertices));
    }
    for (const auto& path : {text, binary, inlineData}) for (bool flip : {true, false}) {
        const auto data = importModelAsset(ModelSource{path.generic_string(), {}, {flip}});
        require(data && data->bindings.size() == 3, "texture transform import failed");
        const auto& material = data->model->meshes.front()->material->material;
        const auto& uv = material.baseColorUV;
        // 旋转四分之一圈，F T F 的水平偏移为 0.25 - 3，垂直偏移为 1 - 0.5。
        require(uv.set == 1 && uv.scale == glm::vec2(-2, 3) &&
            glm::length(uv.offset - glm::vec2(flip ? .25f : -2.75f, .5f)) < 1e-5f &&
            std::abs(uv.rotation - (flip ? 1.5707963f : -1.5707963f)) < 1e-5f &&
            material.emissiveUV == MaterialUV{}, "wrong texture transform or slot");
    }
    fs::resize_file(binary, fs::file_size(binary) - 1);
    require(!importModelAsset(binary.generic_string()), "truncated BIN accepted");
    json.replace(json.find(R"("texCoord":1)"), 12, R"("texCoord":2)");
    std::ofstream(text, std::ios::binary) << json;
    require(!importModelAsset(text.generic_string()), "invalid texture transform selected another UV set");
}

void verifyTextureMapping(const fs::path& fixtures) {
    const auto bytes = readImageBytes((fixtures / "uv_sampler.gltf").string());
    std::string json(bytes.begin(), bytes.end());
    const auto path = fs::path("model-import-test") / "mapping.gltf";
    const auto load = [&](const std::string& materials, const std::string& primitives) {
        const auto prefix = json.substr(0, json.find(R"("materials":)"));
        const auto suffix = json.substr(json.find(R"("nodes":)"));
        std::ofstream(path) << prefix <<
            R"("extensionsUsed":["KHR_materials_pbrSpecularGlossiness","KHR_texture_transform"],"materials":[)" << materials <<
            R"(],"meshes":[{"primitives":[)" << primitives << "]}]," << suffix;
        return importModelAsset(path.generic_string());
    };
    const auto primitive = [](unsigned index) {
        return R"({"attributes":{"POSITION":0,"TEXCOORD_0":1},"material":)" + std::to_string(index) + "}";
    };
    // 未指定材质的 primitive 实际使用 Assimp 的默认材质，必须保留该槽和对应的空键。
    const auto unassigned = load(R"({"name":"unused"})", R"({"attributes":{"POSITION":0,"TEXCOORD_0":1}})");
    require(unassigned && unassigned->model->meshes.size() == 1 && unassigned->model->materials.size() == 1 &&
        unassigned->model->meshes.front()->material == unassigned->model->materials.front() &&
        unassigned->model->version.materialKeys.size() == 1 && unassigned->model->version.materialKeys.front().empty(),
        "referenced default material was lost or assigned a source identity");
    for (bool anonymous : {false, true}) {
        const auto material = [&](int offset) {
            const std::string name = anonymous ? "" : R"("name":"2:Same",)";
            return "{" + name + R"("pbrMetallicRoughness":{"baseColorTexture":{"index":0,
                "extensions":{"KHR_texture_transform":{"offset":[)" + std::to_string(offset) + ",0]}}}}}";
        };
        const auto materials = material(1) + "," + material(2) + "," + material(3);
        for (bool single : {true, false}) {
            // 场景先引用源索引 2，随后可选地引用 0。不能依赖材质名称或连续的源索引。
            auto data = load(materials, single ? primitive(2) : primitive(2) + "," + primitive(0));
            require(data && data->model->meshes.size() == (single ? 1 : 2), "reordered material fixture failed");
            for (size_t i = 0; i < data->model->meshes.size(); ++i) {
                const auto& asset = *data->model->meshes.at(i)->material;
                require(asset.material.baseColorUV.offset.x == (i ? 1 : 3) &&
                    asset.name == (anonymous ? "" : "2:Same") && asset.material.name == asset.name,
                    "source material index or name lost");
            }
        }
    }
    // 同图源、同一材质槽，主图 UV2 无效。备用图仍能选用 UV0 和独立的偏移与过滤。
    const auto fallback = load(R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":0,"texCoord":2}},
        "extensions":{"KHR_materials_pbrSpecularGlossiness":{"diffuseTexture":{"index":1,"texCoord":0,
        "extensions":{"KHR_texture_transform":{"offset":[0.25,0]}}}}}})", primitive(0));
    require(fallback && fallback->images.size() == 1 && fallback->bindings.size() == 1 &&
        fallback->bindings[0].uv.set == 0 && fallback->bindings[0].uv.offset.x == .25f &&
        fallback->bindings[0].sampler.magFilter == TexelFilter::Linear, "same-source backup binding lost");
}

void verifyTextureSelection(const fs::path& fixtures) {
    const fs::path dir = "model-import-test/texture-selection";
    fs::create_directories(dir);
    const auto path = (dir / "priority.gltf").generic_string();
    const auto primary = (dir / "primary.ppm").generic_string();
    const auto backup = (dir / "backup.ppm").generic_string();
    const auto bytes = readModelSnapshot((fixtures / "red.gltf").generic_string());
    std::string json(bytes.begin(), bytes.end());
    const auto first = json.find(R"("images":)");
    const auto last = json.find(R"("meshes":)");
    require(first < last && last != std::string::npos, "missing texture selection fixture");
    // 随库 Assimp 将两个工作流的颜色图映射到同一槽的两个候选，主图优先。
    json.replace(first, last - first, R"(
        "extensionsUsed":["KHR_materials_pbrSpecularGlossiness"],
        "images":[{"uri":"primary.ppm"},{"uri":"backup.ppm"}],
        "textures":[{"source":0},{"source":1}],
        "materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0,"texCoord":0}},
          "extensions":{"KHR_materials_pbrSpecularGlossiness":{"diffuseTexture":{"index":1}}}}],
    )");
    std::ofstream(path) << json;
    const auto writeImage = [](const std::string& file, char red) {
        std::ofstream(file, std::ios::binary) << "P6\n1 1\n255\n" << red << "ab";
    };
    writeImage(primary, 'p');
    writeImage(backup, 'a');
    const auto initial = importModelAsset(path);
    require(initial && initial->bindings.size() == 1 && initial->bindings.front().source == primary &&
        initial->images.at(primary).decoded.pixels && !initial->images.at(backup).decoded.pixels,
        "unused fallback consumed decoded pixel budget");
    const auto digest = contentDigest(readImageBytes(backup));
    const auto& dependencies = initial->model->version.dependencies;
    require(initial->images.at(backup).digest == digest &&
        std::any_of(dependencies.begin(), dependencies.end(), [&](const auto& dependency) {
            return dependency.uri == "file:backup.ppm" && dependency.available && dependency.digest == digest;
        }), "unused fallback lost its dependency digest");

    // 文件等长替换必须改变版本。I/O 阶段结束后的再次改写不能影响已取得的快照。
    writeImage(backup, 'b');
    const auto changed = contentDigest(readImageBytes(backup));
    JobSystem jobs({1, 0, 0});
    auto result = std::make_shared<ModelImportResult>();
    require(jobs.submit(modelImportJobs(ModelSource{path}, 1, JobPriority::Interactive, result)) &&
        jobs.runOne(JobLane::IO) && jobs.runOne(JobLane::CPU) && jobs.runOne(JobLane::IO), "failed to read images");
    writeImage(backup, 'c');
    require(jobs.runOne(JobLane::CPU) && result->complete && result->imported &&
        result->imported->images.at(backup).digest == changed && !result->imported->images.at(backup).decoded.pixels &&
        result->imported->model->version.content != initial->model->version.content,
        "asynchronous fallback version did not use the I/O snapshot");

    std::ofstream(primary, std::ios::binary).close();
    const auto failed = importModelAsset(path);
    require(failed && failed->bindings.size() == 1 && failed->bindings.front().source == backup &&
        !failed->images.at(primary).decoded.error.empty() && failed->images.at(backup).decoded.pixels,
        "failed primary did not retain its diagnostic or select the fallback");

    writeImage(primary, 'p');
    json.replace(json.find(R"("texCoord":0)"), 12, R"("texCoord":2)");
    std::ofstream(path) << json;
    const auto rejected = importModelAsset(path);
    require(rejected && rejected->bindings.size() == 1 && rejected->bindings.front().source == backup &&
        !rejected->images.at(primary).decoded.pixels && rejected->images.at(backup).decoded.pixels,
        "unsupported UV set consumed decoded pixel budget");
}

void verifySamplers(const fs::path& fixtures) {
    const auto file = (fixtures / "uv_sampler.gltf").generic_string();
    const auto data = importModelAsset(file);
    require(data && data->bindings.size() == 3 && data->images.size() == 1, "texture aliases lost or decoded twice");
    const auto& material = data->model->meshes.front()->material->material;
    require(material.baseColorUV.set == 1 && material.emissiveUV.set == 0, "import ignored per-slot UV selection");
    for (const auto& binding : data->bindings) {
        const auto& sampler = binding.sampler;
        if (binding.slot == &Material::diffuseMap) {
            require(binding.srgb && sampler.minFilter == TexelFilter::Nearest &&
                sampler.magFilter == TexelFilter::Nearest && sampler.mipmapMode == MipmapMode::None &&
                sampler.addressMode == SamplerAddressMode::ClampToEdge && sampler.wrapV() == SamplerAddressMode::Repeat,
                "wrong base sampler");
        } else {
            require(binding.srgb == (binding.slot == &Material::emissiveMap) &&
                sampler.minFilter == TexelFilter::Linear && sampler.magFilter == TexelFilter::Linear &&
                sampler.mipmapMode == MipmapMode::Linear && sampler.addressMode == SamplerAddressMode::Repeat &&
                sampler.wrapV() == SamplerAddressMode::MirroredRepeat, "wrong emissive or occlusion sampler");
        }
    }
}

void verifyEmissiveStrength(const fs::path& fixtures) {
    const auto bytes = readImageBytes((fixtures / "packed.gltf").string());
    const std::string source(bytes.begin(), bytes.end());
    const auto pos = source.find(R"("pbrMetallicRoughness")");
    require(pos != std::string::npos, "missing glTF material");
    const auto path = fs::path("model-import-test") / "emission.gltf";
    const auto load = [&](const char* fields) {
        std::ofstream(path) << source.substr(0, pos) << R"("extensions":{"KHR_materials_emissive_strength":{)"
            << fields << "}}," << source.substr(pos);
        return importModelAsset(path.generic_string());
    };
    // 夹具的线性自发光为 (0.2, 0.3, 0.4)。不声明其他扩展，防止漏掉单独的强度扩展。
    const auto hdr = load(R"("emissiveStrength":16)");
    const auto unscaled = load("");
    const auto dark = load(R"("emissiveStrength":0)");
    const auto matches = [](const auto& imported, float strength) {
        if (!imported) return false;
        const auto& material = imported->model->meshes.at(0)->material->material;
        return material.emissiveColor == glm::vec3(.2f, .3f, .4f) && material.emissiveStrength == strength;
    };
    require(matches(hdr, 16.f) && matches(unscaled, 1.f) && matches(dark, 0.f) &&
        !load(R"("emissiveStrength":-1)"), "incorrect glTF emissive strength");
}

void verifyMeshSettings(const fs::path& fixtures) {
    const auto trees = fixtures.parent_path().parent_path() / "resources/objects/windtide";
    for (const auto* file : {"Pine.gltf", "Broadleaf.gltf"}) {
        const auto tree = importModelAsset((trees / file).generic_string());
        require(tree && tree->model->meshes.size() == 3, "missing tree layers");
        for (const auto& mesh : tree->model->meshes) {
            require(mesh->primitives.size() == 1 && mesh->windBend > 0.f && !mesh->meshKey.empty(),
                "missing tree motion or subresource identity");
            const auto& levels = mesh->primitives.front().levels;
            require(levels.size() == 2 && levels[1].geometricError > 0.f && levels[1].bounds.isValid() &&
                levels[1].range.indexCount < levels[0].range.indexCount, "missing reduced tree geometry");
        }
    }
    const auto bytes = readImageBytes((fixtures / "packed.gltf").string());
    const std::string source(bytes.begin(), bytes.end());
    const auto pos = source.find(R"("indices": 1)");
    require(pos != std::string::npos, "missing glTF primitive");
    const auto path = fs::path("model-import-test") / "settings.gltf";
    const auto load = [&](const char* fields) {
        std::ofstream(path) << source.substr(0, pos) << R"("extras":{"renderEngine":{)"
            << fields << "}}," << source.substr(pos);
        return importModelAsset(path.generic_string());
    };
    const auto data = load(R"("windBend":0.125,"castShadows":false)");
    require(data && data->model->meshes.front()->windBend == .125f &&
        !data->model->meshes.front()->castShadows, "missing primitive settings");
    // 首级只有一个三角形，重复引用同一索引不能构成更低精度的 LOD。
    require(!load(R"("lods":[{"indices":1,"error":1}])") && !load(R"("windBend":-1)"),
        "invalid glTF mesh settings accepted");
}

void verifyClearcoat(const fs::path& fixtures) {
    const auto bytes = readImageBytes((fixtures / "packed.gltf").string());
    const std::string source(bytes.begin(), bytes.end());
    const auto pos = source.find(R"("pbrMetallicRoughness")");
    require(pos != std::string::npos, "missing glTF material");
    const auto path = fs::path("model-import-test") / "clearcoat.gltf";
    const auto load = [&](const char* fields) {
        std::ofstream(path) << source.substr(0, pos) << R"("extensions":{"KHR_materials_clearcoat":{)"
            << fields << "}}," << source.substr(pos);
        return importModelAsset(path.generic_string());
    };
    const auto coated = load(R"("clearcoatFactor":0.75,"clearcoatRoughnessFactor":0.125)");
    require(coated && !coated->model->meshes.empty(), "clearcoat glTF import failed");
    const auto& surface = coated->model->meshes.front()->material->material;
    require(surface.clearcoat == .75f && surface.clearcoatRoughness == .125f &&
        surface.roughness == .7f, "clearcoat factors changed the base material");
    const auto empty = load("");
    require(empty && empty->model->meshes.front()->material->material.clearcoat == 0.f &&
        !load(R"("clearcoatFactor":1.1)") && !load(R"("clearcoatRoughnessFactor":-1)"),
        "clearcoat defaults or range check failed");
}

void verifyEmbedded(const fs::path& fixtures) {
    auto data = importModelAsset((fixtures / "packed.gltf").generic_string());
    require(data && data->model->root && data->model->transformedNodeCount &&
        data->model->meshes.size() == 1 && data->images.size() == 1, "incomplete CPU model");
    require(data->model->materials.size() == 1 && data->model->version.materialKeys.size() == 1 &&
        !data->model->version.materialKeys.front().empty() && data->model->materials.front() == data->model->meshes.front()->material,
        "unused glTF fallback leaked into material assets or source keys");
    const auto alias = importModelAsset(ModelSource{(fixtures / "./packed.gltf").generic_string(), {}, {false}});
    require(alias && alias->model->version.key != data->model->version.key &&
        alias->model->version.content == data->model->version.content, "UV option contaminated content identity");
    bool embeddedDependency = false;
    for (const auto& dependency : data->model->version.dependencies)
        embeddedDependency |= dependency.uri.find("embedded:") == 0 && dependency.available &&
            dependency.digest == contentDigest(data->images.begin()->second.embedded);
    require(embeddedDependency, "embedded image digest missing");
    const auto& mesh = *data->model->meshes.front();
    require(!mesh.hasTexCoords1, "single UV mesh advertised UV1");
    require(mesh.vertices.front().texCoords.y != alias->model->meshes.front()->vertices.front().texCoords.y,
        "import option did not reach Assimp");
    require(!mesh.resource && mesh.vertices.size() == 3 && mesh.indices.size() == 3 &&
        mesh.material && !mesh.material->material.normalMap, "unexpected device resource or missing geometry");
    // glTF 复用同一个 PNG 作为颜色、法线和金属粗糙度。解码产物共享，上传编码由槽位决定。
    const auto& [source, image] = *data->images.begin();
    require(!image.embeddedName.empty() && !image.embedded.empty() && image.decoded.pixels &&
        image.decoded.width == 1 && image.decoded.height == 1, "embedded image missing after importer destruction");
    const auto snapshot = readModelSnapshot(data->model->sourcePath);
    require(extractEmbeddedImage(data->model->sourcePath, image.embeddedName, snapshot) == image.embedded &&
        extractEmbeddedImage(data->model->sourcePath, image.embeddedName + "-suffix", snapshot).empty(),
        "embedded extraction ignored the exact material reference");
    const auto again = decodeImage(image.embedded.data(), static_cast<int>(image.embedded.size()));
    require(again.pixels && again.pixels.get()[1] == 128 && image.decoded.pixels.get()[1] == 128,
        "embedded bytes did not survive importer");
    bool color = false, normal = false, packed = false;
    for (const auto& binding : data->bindings) {
        require(binding.source == source && data->model->materials.at(binding.materialIndex) == mesh.material,
            "slot refers to wrong source or material");
        color |= binding.slot == &Material::diffuseMap && binding.srgb;
        normal |= binding.slot == &Material::normalMap && !binding.srgb;
        packed |= binding.slot == &Material::metallicRoughnessMap && !binding.srgb;
    }
    require(color && normal && packed, "missing color or linear slot");
}

void verifyScheduledImport(const fs::path& fixtures) {
    const ModelSource source{(fixtures / "packed.gltf").generic_string()};
    auto expected = importModelAsset(source);
    require(expected != nullptr, "missing import reference");
    auto result = std::make_shared<ModelImportResult>();
    JobSystem manual({1, 0, 0});
    auto group = modelImportJobs(source, 42, JobPriority::Interactive, result);
    require(group.context.projectGeneration == 42 && group.priority == JobPriority::Interactive &&
        manual.submit(std::move(group)) && !manual.runOne(JobLane::CPU), "CPU work escaped I/O dependency");
    require(manual.runOne(JobLane::IO) && result->phase == ModelPhase::Reading &&
        manual.runOne(JobLane::CPU) && result->phase == ModelPhase::Decoding &&
        !manual.runOne(JobLane::CPU) && manual.runOne(JobLane::IO) && !result->complete &&
        manual.runOne(JobLane::CPU) && result->complete && result->phase == ModelPhase::WaitingForUpload &&
        result->imported && result->imported->model->version.content == expected->model->version.content,
        "incorrect import stage order");
    auto cancelled = std::make_shared<ModelImportResult>();
    require(manual.submit(modelImportJobs(source, 43, JobPriority::Background, cancelled)) &&
        manual.runOne(JobLane::IO), "initial read rejected");
    cancelled->cancellation.cancel();
    require(manual.runOne(JobLane::CPU) && cancelled->complete && !cancelled->imported &&
        !manual.runOne(JobLane::IO), "cancelled dependency continued");

    JobSystem pool({4, 2, 2});
    std::vector<std::shared_ptr<ModelImportResult>> results;
    for (int i = 0; i < 4; ++i) {
        results.push_back(std::make_shared<ModelImportResult>());
        require(pool.submit(modelImportJobs(source, 44, JobPriority::Background, results.back())),
            "parallel model rejected");
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (const auto& item : results) {
        while (!item->complete && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        require(item->complete && !item->error && item->imported &&
            item->imported->model->version.content == expected->model->version.content &&
            item->imported->model != expected->model, "parallel import mismatch");
    }
}

void verifyDegenerateTangents(const fs::path& fixtures) {
    const auto imported = importModelAsset((fixtures / "tangent_basis.obj").generic_string());
    require(imported && imported->model->meshes.size() == 1, "tangent fixture import failed");
    const auto& mesh = *imported->model->meshes.front();
    require(mesh.hasTangents && mesh.vertices.size() == 6, "tangent fixture lost its basis");
    for (const auto& vertex : mesh.vertices) {
        require(std::isfinite(glm::dot(vertex.tangent, vertex.tangent)) &&
            std::isfinite(glm::dot(vertex.bitangent, vertex.bitangent)), "invalid tangent reached a mesh");
        // 第二个三角形的 UV 和法线给出有效的切线，不能按整张网格禁用法线贴图。
        if (vertex.position.x >= 2.f)
            require(std::abs(vertex.tangent.x) > .99f && std::abs(vertex.bitangent.y) > .99f,
                "valid adjacent tangent was lost");
    }
}

void verifyCompanions(const fs::path& fixtures) {
    const auto obj = importModelAsset((fixtures / "legacy.obj").generic_string());
    require(obj && !obj->model->meshes.empty() && obj->model->meshes.front()->material &&
        obj->model->meshes.front()->material->material.shininess == 20.f, "relative MTL was not read");

    // 从现有 glTF 派生伴随文件测试，外部二进制按夹具的三个 bufferView 排列。
    const auto bytes = readImageBytes((fixtures / "red.gltf").string());
    std::string text(bytes.begin(), bytes.end());
    const auto begin = text.find("data:application/octet-stream;base64,");
    require(begin != std::string::npos, "missing fixture buffer");
    text.replace(begin, text.find('"', begin) - begin, "buffers/triangle.bin");
    const fs::path dir = "model-import-test";
    fs::create_directories(dir / "buffers");
    const float attributes[] = {-.5f,-.5f,0, .5f,-.5f,0, 0,.5f,0, 0,0, 1,0, .5f,1};
    const unsigned short indices[] = {0,1,2};
    {
        std::ofstream binary(dir / "buffers/triangle.bin", std::ios::binary);
        binary.write(reinterpret_cast<const char*>(attributes), sizeof(attributes));
        binary.write(reinterpret_cast<const char*>(indices), sizeof(indices));
        std::ofstream model(dir / "triangle.gltf");
        model << text;
        require(model.good() && binary.good(), "could not create external buffer fixture");
    }
    const auto gltf = importModelAsset((dir / "triangle.gltf").generic_string());
    require(gltf && !gltf->model->meshes.empty() && gltf->model->meshes.front()->vertices.size() == 3,
        "external glTF buffer was not read");
    const auto& missing = gltf->images.at((dir / "missing-normal.png").generic_string());
    require(!missing.decoded.pixels && !missing.decoded.error.empty(), "missing normal map lost diagnostic");
}
}

int main(int argc, char** argv) try {
    require(argc == 2, "expected fixture directory");
    const auto beyondImage = std::uintmax_t((std::numeric_limits<int>::max)()) + 1;
    require(fitsImageDecoder(beyondImage - 1) && !fitsImageDecoder(beyondImage) &&
        fitsModelSnapshot(beyondImage) == (EncodedImage{}.max_size() >= beyondImage &&
            static_cast<std::uintmax_t>((std::numeric_limits<std::streamsize>::max)()) >= beyondImage), "wrong model or image size limit");
    verifyManifest();
    verifyVersions();
    verifyPackedWeights();
    verifyMultipleGltfJointSets(argv[1]);
    verifyImportedDeformation(argv[1]);
    verifyOffsetPoses(argv[1]);
    verifyPoseKeyLimits();
    verifyDeformationSpace();
    verifyColladaClip(argv[1]);
    verifySmallColladaRestScale(argv[1]);
    verifyNonUnitAnimationTickRate(argv[1]);
    verifyImportedKeys(argv[1]);
    verifyClearcoat(argv[1]);
    verifyMeshSettings(argv[1]);
    verifyEmissiveStrength(argv[1]);
    verifyUVs(argv[1]);
    verifySamplers(argv[1]);
    verifyTextureTransforms(argv[1]);
    verifyTextureMapping(argv[1]);
    verifyTextureSelection(argv[1]);
    verifyEmbedded(argv[1]);
    verifyCompanions(argv[1]);
    verifyDegenerateTangents(argv[1]);
    verifyScheduledImport(argv[1]);
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
