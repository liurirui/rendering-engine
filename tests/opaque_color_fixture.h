#pragma once

#include "compute_buffer_fixture.h"
#include "mesh_upload_fixture.h"
#include <Application/MaterialTextures.h>
#include <Application/MeshEditing.h>
#include <Application/ProjectDocument.h>
#include <sstream>
#include <Renderer/RenderQueueBuilder.h>
#include <Renderer/RenderQueue.h>
#include <Renderer/SceneExtraction.h>
#include "shader_include_fixture.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Assets/MeshBasis.h>
#include <Engine/Assets/MeshRange.h>
#include <Engine/Base/Camera.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <thread>
#include <fstream>
#include <functional>
#include <iostream>
#include <optional>

namespace surface_test {

inline void verifyMissingUV(realtimerenderingengine::AssetManager& assets, shader_test::IncludeSources& files,
    const realtimerenderingengine::MaterialTexture& image) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    std::ifstream file("tests/fixtures/two_uv.gltf");
    const std::string original(std::istreambuf_iterator<char>(file), {});
    auto single = original;
    const auto second = single.find("TEXCOORD_1");
    require(second != std::string::npos, "second UV source not found");
    const auto comma = single.rfind(',', second);
    single.erase(comma, single.find('}', second) - comma);
    files.write("change.gltf", original);
    const auto path = (files.root / "change.gltf").generic_string();
    auto dual = assets.loadModelAsset(path);
    Scene scene("Missing UV");
    require(dual && scene.attach(Scene::instantiateModel(*dual)), "UV reload setup failed");
    auto* node = scene.getMeshNodes().front();
    auto& mesh = *node->getMeshes().front();
    MaterialUV uv;
    uv.set = 1;
    EditHistory history;
    const auto local = MaterialTarget::capture(scene, mesh, MaterialScope::Instance).value();
    require(editMaterial(history, scene, local, {{"uv.baseColor", uv}, {"map.baseColor", image}}),
        "valid UV1 edit rejected");
    RenderQueue queue;
    const auto build = [&] { RenderQueueBuilder().build(extractRenderFrameInput(scene), CameraView{}, queue); };
    files.write("change.gltf", single);
    auto mono = assets.reimportModelAsset(ModelSource{path});
    require(mono && scene.refreshModel(*mono) == 1, "could not remove UV1");
    build();
    require(queue.stats.missingUVs.size() == 1 && queue.stats.missingUVs.front().find(
        "node=" + std::to_string(node->getId()) + " slot=0 map.baseColor UV1") != std::string::npos &&
        queue.opaqueOrder.size() == 1 && !queue.opaqueItems()[0].material->hasDiffuseMap() &&
        mesh.resolvedMaterial().hasDiffuseMap() && mesh.resolvedMaterial().baseColorUV.set == 1,
        "missing UV after refresh was silent or mutated the instance");
    files.write("change.gltf", original);
    auto restored = assets.reimportModelAsset(ModelSource{path});
    require(restored && scene.refreshModel(*restored) == 1, "could not restore UV1");
    build();
    require(queue.stats.missingUVs.empty() && queue.opaqueItems()[0].material->hasDiffuseMap(),
        "restored UV did not restore the original map");

    // 同一资产被两种布局引用。已有单 UV 对象固定 UV0，稍后从缓存挂接的对象没有这项覆盖。
    Scene mixed("Mixed UV");
    files.write("single.gltf", single);
    const auto singlePath = (files.root / "single.gltf").generic_string();
    auto cachedSingle = assets.loadModelAsset(singlePath);
    require(cachedSingle != nullptr, "missing UV0-only model");
    auto singleNode = Scene::instantiateModel(*cachedSingle);
    require(mixed.attach(std::move(singleNode)), "could not attach single UV mesh");
    auto& first = *mixed.getMeshNodes().front()->getMeshes().front();
    require(first.setMaterialOverride("uv.baseColor", MaterialUV{}), "explicit UV0 failed");
    const auto shared = MaterialTarget::capture(mixed, first, MaterialScope::Shared).value();
    require(!editMaterial(history, mixed, shared, {{"uv.baseColor", uv}}), "absent shared UV accepted");
    auto dualNode = std::make_unique<SceneNode>("dual");
    auto copy = std::make_unique<Mesh>(first);
    copy->source = mesh.geometryAsset();
    copy->resetMaterialInstance();
    auto* both = copy.get();
    dualNode->addMesh(std::move(copy));
    require(mixed.attach(std::move(dualNode)), "could not attach dual UV mesh");
    const auto valid = MaterialTarget::capture(mixed, *both, MaterialScope::Shared).value();
    require(editMaterial(history, mixed, valid, {{"uv.baseColor", uv}, {"map.baseColor", image}}),
        "legal shared UV rejected");
    auto cached = assets.loadModelAsset(singlePath);
    require(cached == cachedSingle, "lost model cache");
    // 复用单 UV 版本的同一资产对象，再加入没有覆盖的第三个实例。
    require(mixed.attach(Scene::instantiateModel(*cached)), "late attach failed");
    RenderQueueBuilder().build(extractRenderFrameInput(mixed), CameraView{}, queue);
    std::size_t sampled = 0;
    for (const auto index : queue.opaqueOrder) sampled += queue.items[index].material->hasDiffuseMap();
    require(queue.stats.missingUVs.size() == 1 && sampled == 2 && history.undo(mixed),
        "mixed layouts shared an invalid snapshot or blocked undo");
}

template<class BeginFrame, class EndFrame, class ReadPixels>
void verifyOpaqueColor(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, EndFrame endFrame, ReadPixels readPixels, const std::function<void()>& rejectCopy = {},
    const std::function<void()>& failCopyDraw = {}) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    AssetManager assets(context, ".");
    Scene scene("Opaque color and sorted transparency");
    const Camera camera({0.f, 0.f, 3.f});
    Renderer renderer(context, assets);
    renderer.resize(81, 47);

    MeshAsset quad;
    quad.hasNormals = true;
    for (const glm::vec3 position : {glm::vec3(-1, -1, 0), glm::vec3(1, -1, 0), glm::vec3(1, 1, 0), glm::vec3(-1, 1, 0)}) {
        MeshVertex vertex{};
        vertex.position = position;
        vertex.normal = {0, 0, 1};
        quad.vertices.push_back(vertex);
        quad.localBounds.encapsulate(position);
    }
    quad.indices = {0, 1, 2, 0, 2, 3};
    const auto geometry = assets.loadProceduralMesh("opaque-color:quad", quad);
    require(geometry != nullptr, "opaque color fixture mesh could not be uploaded");
    const auto addSurface = [&](const char* name, glm::vec3 position, glm::vec2 halfExtent,
        glm::vec3 emission, float opacity) {
        auto material = std::make_shared<MaterialAsset>();
        material->material.workflow = MaterialWorkflow::MetallicRoughness;
        material->material.diffuseColor = glm::vec3(0.f);
        material->material.emissiveColor = emission;
        material->material.opacity = opacity;
        material->material.alphaMode = opacity == 1.f ? MaterialAlphaMode::Opaque : MaterialAlphaMode::Blend;
        auto mesh = Mesh::fromAsset(geometry);
        require(mesh != nullptr, "cannot bind shared panel geometry");
        mesh->publishSourceMaterial(material);
        mesh->castShadows = false;
        auto node = std::make_unique<SceneNode>(name);
        node->getTransform().setLocalPosition(position);
        node->getTransform().setLocalScale(glm::vec3(halfExtent, 1.f));
        node->addMesh(std::move(mesh));
        auto* result = node.get();
        require(scene.attach(std::move(node)), "opaque color fixture could not attach a surface");
        return result;
    };
    const glm::vec3 baseColor(1.5f, .25f, .75f), farColor(0.f, 2.f, 0.f), nearColor(0.f, 0.f, 3.f);
    auto* base = addSurface("Opaque base", {0, 0, 0}, {.65f, .58f}, baseColor, 1.f);
    // 先插入近层来检验排序。背后的强发光片元若通过深度测试，会改变参考值。
    auto* nearLayer = addSurface("Near layer", {0, 0, 1.f}, {.30f, .35f}, nearColor, .25f);
    addSurface("Far layer", {0, 0, .55f}, {.45f, .40f}, farColor, .5f);
    addSurface("Hidden layer", {0, 0, -.35f}, {.30f, .30f}, {8.f, 0, 0}, .75f);
    const glm::vec3 markerPosition(1.15f, .55f, .4f);
    auto& marker = *scene.addPointLight(markerPosition, {1, 0, 0}, 0.f).getLight();
    marker.castShadows = false;

    RenderFrameOptions options;
    options.clearColor = {.09f, .2f, .7f, .4f};
    options.captureSceneHistory = true;
    options.exportSceneDepth = true;
    options.exportSceneVelocity = true;
    const auto capture = [&](const Texture2D* hostTexture = nullptr, std::size_t failedPasses = 0) {
        beginFrame();
        if (hostTexture) context.bindTexture2D(0, hostTexture);
        const auto frame = renderer.renderFrame(scene, camera, options);
        endFrame();
        require(frame.color && renderer.getLastRenderGraphStats().failedPassCount == failedPasses,
            "opaque color fixture did not publish a scene");
        return frame;
    };
    const auto projectPixel = [&](glm::ivec2 extent, glm::vec3 world) {
        const auto view = camera.getView(static_cast<float>(extent.x) / extent.y);
        const auto clip = view.viewProjection() * glm::vec4(world, 1.f);
        return glm::ivec2((glm::vec2(clip) / clip.w * .5f + .5f) * glm::vec2(extent));
    };
    const auto pixelIndex = [](glm::ivec2 extent, glm::ivec2 pixel) { return pixel.y * extent.x + pixel.x; };
    const auto close = [](const glm::vec4& actual, const glm::vec4& expected) { return glm::length(actual - expected) < .0002f; };
    // 四边形沿左下到右上的对角线拆分。右侧三角形从第 0 个索引开始，左侧从第 3 个开始。
    for (const auto type : {IndexType::UInt16, IndexType::UInt32}) {
        const auto resource = std::make_shared<MeshResource>(context, quad.vertices, quad.indices,
            true, false, false, false, type);
        require(resource->isValid() && resource->indexType() == type, "range fixture index format mismatch");
        RenderFrameInput input;
        input.historyKey = 20;
        const auto addTriangle = [&](glm::vec3 color, float roughness) {
            auto asset = std::make_shared<MaterialAsset>();
            asset->material.workflow = MaterialWorkflow::MetallicRoughness;
            asset->material.diffuseColor = glm::vec3(0);
            asset->material.emissiveColor = color;
            asset->material.roughness = roughness;
            auto& instance = input.instances.emplace_back();
            instance.meshResource = resource;
            instance.materialAsset = asset;
            instance.localBounds = quad.localBounds;
            instance.castShadows = false;
            return asset;
        };
        const auto right = addTriangle({1, 0, 0}, .25f);
        const auto left = addTriangle({0, 1, 0}, .75f);
        auto rangeOptions = options;
        rangeOptions.exportNormalRoughness = true;
        const auto draw = [&](bool showRight, bool showLeft) {
            input.instances[0].range = MeshRange{0, showRight ? 3u : 0u};
            input.instances[1].range = MeshRange{3, showLeft ? 3u : 0u};
            beginFrame();
            const auto frame = renderer.renderFrame(input, camera, rangeOptions);
            endFrame();
            require(frame.color && frame.currentSceneHistory && frame.sceneNormalRoughness &&
                !renderer.getLastRenderGraphStats().failedPassCount, "range fixture lost a surface output");
            const auto& stats = renderer.getRenderStats();
            const auto count = unsigned(showRight) + unsigned(showLeft);
            require(stats.visibleItems == count && stats.visibleTriangles == count, "empty or partial range counted as a mesh");
            const auto colors = readPixels(*frame.color);
            const auto history = readPixels(*frame.currentSceneHistory);
            const auto surfaces = readPixels(*frame.sceneNormalRoughness);
            const auto check = [&](float x, bool shown, const Material& material) {
                const auto i = pixelIndex(frame.sceneExtent, projectPixel(frame.sceneExtent, {x, 0, 0}));
                const auto expected = glm::mix(glm::vec3(rangeOptions.clearColor), material.emissiveColor,
                    shown ? material.opacity : 0.f);
                require(glm::length(glm::vec3(colors.at(i)) - expected) < .0002f, "range drew the wrong triangle or material");
                // 平面在相机前方 3 个单位。隐藏和透明段都不应写入不透明表面或深度。
                const bool covered = shown && !material.isTransparent();
                require(std::abs(history.at(i).a - (covered ? 3.f : 0.f)) < .0003f, "range depth mismatch");
                const auto surface = surfaces.at(i);
                require(covered ? surface.a == 1.f && std::abs(surface.b - material.roughness) < .51f / 255.f :
                    surface == glm::vec4(0), "range surface coverage or roughness mismatch");
            };
            check(.5f, showRight, right->material);
            check(-.5f, showLeft, left->material);
        };
        draw(true, true);
        draw(false, true);
        draw(true, false);
        draw(true, true);
        left->material.alphaMode = MaterialAlphaMode::Blend;
        left->material.opacity = .5f;
        draw(true, true);
        // 原资源右半段与左半段共享。重导后只剩右侧，手工选择的左侧须保留旧资源。
        auto source = std::make_shared<MeshAsset>(quad);
        source->meshKey = "quad";
        source->materialKey = "paint";
        source->material = left;
        source->resource = resource;
        left->material.alphaMode = MaterialAlphaMode::Opaque;
        left->material.opacity = 1.f;
        auto shorter = std::make_shared<MeshAsset>(*source);
        shorter->indices.resize(3);
        shorter->resource = std::make_shared<MeshResource>(context, shorter->vertices, shorter->indices,
            true, false, false, false, type);
        shorter->material = right;
        ModelAsset model;
        model.meshes.push_back(shorter);
        Scene reload("shorter mesh");
        auto node = std::make_unique<SceneNode>("two slots");
        node->addMesh(std::make_unique<Mesh>());
        auto& part = *node->getMeshes().front();
        part.source = source;
        part.localBounds = quad.localBounds;
        part.publishSourceMaterial(left);
        node->addMesh(std::make_unique<Mesh>(part));
        auto& whole = *node->getMeshes().back();
        part.range = MeshRange{3, 3};
        require(shorter->resource->isValid() && reload.attach(std::move(node)) && reload.refreshModel(model) == 1 &&
            whole.geometryAsset()->resource == shorter->resource && part.geometryAsset()->resource == resource && part.source == source &&
            part.range == MeshRange{3, 3}, "shortened mesh displaced an explicit segment");
        beginFrame();
        const auto restored = renderer.renderFrame(reload, camera, rangeOptions);
        endFrame();
        require(restored.color && !renderer.getLastRenderGraphStats().failedPassCount, "shortened mesh frame failed");
        const auto rgb = readPixels(*restored.color);
        const auto at = [&](float x) {
            return glm::vec3(rgb.at(pixelIndex(restored.sceneExtent, projectPixel(restored.sceneExtent, {x, 0, 0}))));
        };
        require(glm::length(at(.5f) - right->material.emissiveColor) < .0002f &&
            glm::length(at(-.5f) - left->material.emissiveColor) < .0002f, "retained segment disappeared");
        std::cout << backend << " shorter mesh: refreshed whole and retained segment visible\n";
        std::cout << backend << " index ranges " << (type == IndexType::UInt16 ? "UInt16" : "UInt32")
                  << ": first=0/3 red/green, hidden separately, restored, blended left, surface and depth verified\n";
    }
    {
        // 沿对角线断开共享顶点，使面 1 的修改只覆盖左侧。交换 U、V 后切线指向 +Y，副切线指向 +X。
        MeshAsset splitQuad;
        splitQuad.hasNormals = splitQuad.hasTexCoords = true;
        for (auto index : quad.indices) {
            auto vertex = quad.vertices[index];
            vertex.normal = {0, -.6f, .8f};
            vertex.texCoords = {vertex.position.y, vertex.position.x};
            splitQuad.indices.push_back(static_cast<unsigned>(splitQuad.vertices.size()));
            splitQuad.vertices.push_back(vertex);
        }
        const auto source = assets.loadProceduralMesh("opaque-color:editable-basis", splitQuad);
        require(source != nullptr, "editable basis mesh unavailable");
        const auto mapped = [&](glm::vec4 pixel) {
            TextureDesc desc;
            desc.width = desc.height = 1;
            desc.format = TextureFormat::RGBA32_Float;
            const TextureUpload2D upload{&pixel, sizeof(pixel)};
            auto asset = std::make_shared<MaterialAsset>();
            asset->material.normalMap = context.createTexture2D(desc, &upload);
            require(asset->material.hasNormalMap(), "basis probe texture unavailable");
            return asset;
        };
        const auto plain = std::make_shared<MaterialAsset>();
        const auto tangent = mapped({1, .5f, .5f, 1});
        const auto bitangent = mapped({.5f, 1, .5f, 1});
        const auto snapshot = [](const MeshAsset& asset, const std::shared_ptr<MaterialAsset>& material) {
            RenderFrameInput input;
            auto& item = input.instances.emplace_back();
            item.meshResource = asset.resource;
            item.materialAsset = material;
            item.localBounds = asset.localBounds;
            item.supportsNormalMapping = asset.hasNormals && asset.hasTexCoords && asset.hasTangents;
            item.castShadows = false;
            return input;
        };
        const auto checkBasis = [&](Renderer& viewport, const RenderFrameInput& input,
            glm::vec2 right, glm::vec2 left, float roughness) {
            RenderFrameOptions probe;
            probe.exportNormalRoughness = true;
            beginFrame();
            const auto frame = viewport.renderFrame(input, camera, probe);
            endFrame();
            require(frame.sceneNormalRoughness && !viewport.getLastRenderGraphStats().failedPassCount,
                "edited basis surface not rendered");
            const auto pixels = readPixels(*frame.sceneNormalRoughness);
            const auto matches = [&](float x, glm::vec2 expected) {
                const auto i = pixelIndex(frame.sceneExtent, projectPixel(frame.sceneExtent, {x, 0, 0}));
                const auto actual = pixels.at(i);
                return actual.a == 1.f && std::abs(actual.b - roughness) < .51f / 255.f &&
                    glm::all(glm::lessThanEqual(glm::abs(glm::vec2(actual) - expected), glm::vec2(.51f / 255.f)));
            };
            require(matches(.5f, right) && matches(-.5f, left), "edited basis face, direction or roughness mismatch");
        };
        const auto check = [&](const RenderFrameInput& input, glm::vec2 right, glm::vec2 left) {
            checkBasis(renderer, input, right, left, 1.f);
        };
        // 旧法线 (0,-.6,.8) 上正交化的 +Y 为 (0,.8,.6)。八面体编码时两者的 L1 范数均为 1.4。
        const glm::vec2 oldNormal(.5f, 2.f / 7.f), oldTangent(.5f, 11.f / 14.f);
        const auto original = snapshot(*source, plain);
        check(original, oldNormal, oldNormal);
        const auto initialStats = assets.getMeshResourceStats();
        const auto generated = assets.editMesh(*source, {{{0, 6}, std::nullopt, MeshBasisMode::Tangents}});
        const auto fullStats = assets.getMeshResourceStats();
        require(generated && generated->hasTangents && fullStats.patchCount == initialStats.patchCount + 1 &&
            fullStats.patchBytes == initialStats.patchBytes + 6 * sizeof(MeshVertex), "expected six tangent updates");
        const auto beforeNormals = snapshot(*generated, plain);
        const auto beforeTangents = snapshot(*generated, tangent);
        check(beforeNormals, oldNormal, oldNormal);
        check(beforeTangents, oldTangent, oldTangent);
        const auto edited = assets.editMesh(*generated, {{{0, 6}, 1u, MeshBasisMode::NormalsAndTangents}});
        const auto localStats = assets.getMeshResourceStats();
        require(edited && edited->resource != generated->resource && localStats.patchCount == fullStats.patchCount + 1 &&
            localStats.patchBytes == fullStats.patchBytes + 3 * sizeof(MeshVertex), "expected three local vertex updates");
        check(snapshot(*edited, plain), oldNormal, {.5f, .5f});
        check(snapshot(*edited, tangent), oldTangent, {.5f, 1});
        check(snapshot(*edited, bitangent), {1, .5f}, {1, .5f});
        check(original, oldNormal, oldNormal);
        check(beforeNormals, oldNormal, oldNormal);
        check(beforeTangents, oldTangent, oldTangent);
        std::cout << backend << " edited basis: left N +Z, T +Y, B +X, right and previous versions unchanged, bytes "
                  << fullStats.patchBytes - initialStats.patchBytes << '/' << localStats.patchBytes - fullStats.patchBytes << '\n';

        // 两次独立创建同一预设。前景遮挡片隐藏后，射线和渲染都应命中后方的独立副本。
        const auto file = std::filesystem::temp_directory_path() / (newPersistentId() + ".renderproj");
        for (bool reopen : {false, true}) {
            AssetManager projectAssets(context, ".");
            Scene world("Basis project");
            const auto initial = projectAssets.loadProceduralMesh("preset:split-quad", splitQuad);
            require(initial != nullptr, "project geometry unavailable");
            const auto attach = [&](const char* name, glm::vec3 position) {
                auto node = std::make_unique<SceneNode>(name);
                node->getTransform().setLocalPosition(position);
                auto mesh = std::make_unique<Mesh>();
                mesh->source = initial;
                mesh->publishGeometry(initial);
                mesh->publishSourceMaterial(std::make_shared<MaterialAsset>());
                node->addMesh(std::move(mesh));
                auto* result = node.get();
                require(world.attach(std::move(node)), "could not attach preset mesh");
                return result;
            };
            auto* target = attach("Edited", {0, 0, 0});
            auto& copy = *target->getMeshes().front();
            auto& front = *attach("Front", {0, 0, 1})->getMeshes().front();
            auto& peer = *attach("Peer", {4, 0, 0})->getMeshes().front();
            front.effectiveMaterialAsset()->material.roughness = .25f;
            const auto originalMaterial = copy.effectiveMaterialAsset();
            ProjectDocument project(world, projectAssets, "basis");
            if (reopen) {
                require(project.open(file), "failed to reopen the edited mesh project");
            } else {
                auto& history = project.history();
                require(editMeshBasis(history, world, projectAssets, copy, MeshEditScope::Shared, MeshBasisMode::Tangents) &&
                    editMeshBasis(history, world, projectAssets, copy, MeshEditScope::Instance, MeshBasisMode::NormalsAndTangents, 1u) &&
                    setMeshMaterial(history, world, copy, front.effectiveMaterialAsset()) && setMeshVisible(history, world, front, false) &&
                    project.save(file), "could not save mesh edits");
                std::ifstream saved(file);
                std::string magic;
                require((saved >> magic) && magic == "render-project-v4", "mesh project did not use version 4");
            }
            const auto hit = world.pickRay({-.5, 0, 3}, {0, 0, -1});
            require(hit && hit->node == target->getId() && hit->slot == copy.slotId() && hit->face == 1 &&
                !front.visible && copy.originalMaterialAsset() == originalMaterial &&
                copy.effectiveMaterialAsset() == front.effectiveMaterialAsset() && copy.hasMaterialBindingOverride() &&
                front.geometryAsset() == peer.geometryAsset() && front.geometryAsset() != initial &&
                copy.geometryAsset() != front.geometryAsset() && front.geometryAsset()->hasTangents && copy.geometryAsset()->hasTangents,
                "mesh project lost picking, visibility, original material or shared geometry");
            Renderer viewport(context, projectAssets);
            viewport.resize(81, 47);
            checkBasis(viewport, extractRenderFrameInput(world), oldNormal, {.5f, .5f}, .25f);
        }
        std::filesystem::remove(file);
        std::cout << backend << " reopened mesh v2: shared pair, independent face 1 picked, left N +Z, roughness 0.25\n";
    }
    const glm::vec4 expectedBlend(glm::mix(glm::mix(baseColor, farColor, .5f), nearColor, .25f), 1.f);
    // 无直射与环境贴图时，单位环境色使线性 HDR 等于基础色。左右两块共用几何和基础资产。
    {
        auto* left = addSurface("Left", {-1.2f, 0, 0}, {.24f, .24f}, {}, 1.f);
        auto* right = addSurface("Right", {1.2f, 0, 0}, {.24f, .24f}, {}, 1.f);
        auto& a = *left->getMeshes().front();
        auto& b = *right->getMeshes().front();
        b.publishSourceMaterial(a.effectiveMaterialAsset());
        a.effectiveMaterialAsset()->material.ambientColor = glm::vec3(1);
        a.effectiveMaterialAsset()->material.diffuseColor = glm::vec3(1);
        EditHistory history;
        const auto local = MaterialTarget::capture(scene, a, MaterialScope::Instance).value();
        const auto shared = MaterialTarget::capture(scene, b, MaterialScope::Shared).value();
        auto verify = [&](glm::vec3 leftColor, std::optional<glm::vec3> rightColor) {
            const auto frame = capture();
            const auto pixels = readPixels(*frame.color);
            auto sample = [&](float x) {
                const auto xy = projectPixel(frame.sceneExtent, {x, 0, 0});
                return pixels.at(pixelIndex(frame.sceneExtent, xy));
            };
            const auto expectedRight = rightColor ? glm::vec4(*rightColor, 1) : options.clearColor;
            require(close(sample(-1.2f), glm::vec4(leftColor, 1)) && close(sample(1.2f), expectedRight),
                "material preview did not match edited colors");
            return sample(0.f);
        };
        const glm::vec3 red(1, 0, 0), green(0, 1, 0), white(1);
        require(editMaterial(history, scene, local, {{"baseColor", red}}), "preview instance edit failed");
        verify(red, white);
        require(editMaterial(history, scene, shared, {{"baseColor", green}, {"roughness", .25f}}) &&
            a.resolvedMaterial().roughness == .25f && b.resolvedMaterial().roughness == .25f,
            "preview failed to inherit shared roughness");
        verify(red, green);
        require(history.undo(scene) && history.undo(scene), "preview undo failed");
        verify(white, white);
        std::cout << backend << " material preview: red/white, red/green, white/white after undo\n";

        // 左块换用中央底板的基础材质，保留自己的粗糙度，不应带走底板实例的绿色自发光覆盖。
        auto& donor = *base->getMeshes().front();
        const auto donorTarget = MaterialTarget::capture(scene, donor, MaterialScope::Instance).value();
        require(editMaterial(history, scene, donorTarget, {{"emissive", green}}) &&
            editMaterial(history, scene, local, {{"roughness", .375f}}) &&
            setMeshMaterial(history, scene, a, donor.effectiveMaterialAsset()) &&
            a.resolvedMaterial().roughness == .375f, "mesh material assignment dropped a local override");
        const glm::vec4 greenBlend(glm::mix(glm::mix(green, farColor, .5f), nearColor, .25f), 1.f);
        require(close(verify(baseColor, white), greenBlend), "material assignment changed donor appearance");
        // 单独隐藏右块时中央仍有透明叠层，隔离左块时中央也必须恢复清屏色。
        require(setMeshVisible(history, scene, b, false) && close(verify(baseColor, std::nullopt), greenBlend) &&
            history.undo(scene), "slot visibility changed another surface");
        require(isolateMesh(history, scene, a) && close(verify(baseColor, std::nullopt), options.clearColor) &&
            history.undo(scene) && close(verify(baseColor, white), greenBlend), "isolated mesh or undo rendered wrong slots");
        require(history.undo(scene) && a.effectiveMaterialAsset() == b.effectiveMaterialAsset() &&
            a.resolvedMaterial().roughness == .375f && close(verify(white, white), greenBlend),
            "material undo did not restore the original mesh binding");
        require(history.undo(scene) && history.undo(scene) && close(verify(white, white), expectedBlend),
            "earlier material edits did not survive the mesh command round trip");
        std::cout << backend << " mesh commands: assigned base, hidden right, isolated left, restored white/white\n";
        scene.detach(left);
        scene.detach(right);
    }
    const auto regular = capture();
    const auto reference = readPixels(*regular.color);
    const auto center = pixelIndex(regular.sceneExtent, regular.sceneExtent / 2);
    require(!regular.opaqueColor && close(reference[center], expectedBlend), "default sorted blend did not match the over equation");

    options.exportOpaqueColor = true;
    if (rejectCopy) {
        rejectCopy();
        const auto fallback = capture();
        require(!fallback.opaqueColor && close(readPixels(*fallback.color)[center], expectedBlend),
            "a failed copy hid the scene or prevented sorted transparency");
    }
    const auto split = capture();
    require(split.opaqueColor && split.opaqueColor != split.color && split.sceneDepth && split.currentSceneHistory &&
        split.opaqueColor->width() == 81 && split.opaqueColor->height() == 47 && split.opaqueColor->desc().samples == 1,
        "the opaque snapshot has the wrong grid, storage or frame lifetime");
    const auto splitImage = readPixels(*split.color);
    require(reference.size() == splitImage.size() && std::equal(reference.begin(), reference.end(), splitImage.begin(), close),
        "splitting the forward pass changed sorted transparency");
    const auto opaque = readPixels(*split.opaqueColor);
    require(close(opaque[center], glm::vec4(baseColor, 1.f)) && close(opaque.front(), options.clearColor),
        "opaque snapshot contains a transparent layer or skipped the HDR background");
    require(std::abs(readPixels(*split.currentSceneHistory)[center].a - 3.f) < .0003f,
        "transparent layers changed opaque depth in scene history");

    options.debugLightMarkers = true;
    nearLayer->getTransform().setLocalPosition({.04f, 0, 1.f});
    const auto moved = capture();
    const auto markerIndex = pixelIndex(moved.sceneExtent, projectPixel(moved.sceneExtent, markerPosition));
    require(moved.opaqueColor && readPixels(*moved.color)[markerIndex].r > 2.f &&
        close(readPixels(*moved.opaqueColor)[markerIndex], options.clearColor), "debug light leaked into the opaque snapshot");
    require(moved.sceneVelocity && moved.sceneVelocityValidity && readPixels(*moved.sceneVelocityValidity)[center].r > .99f &&
        glm::length(glm::vec2(readPixels(*moved.sceneVelocity)[center])) < .0001f, "moving transparency changed opaque velocity");

    options.debugLightMarkers = false;
    options.sceneSamples = 4;
    const auto multisample = capture();
    if (multisample.sceneSamples > 1) {
        require(!multisample.opaqueColor && close(readPixels(*multisample.color)[center], expectedBlend),
            "requesting opaque color changed normal MSAA or published an unresolved snapshot");
    }
    options.sceneSamples = 1;
    options.renderScale = .67f;
    renderer.resize(103, 61);
    const auto resized = capture();
    require(resized.opaqueColor && glm::ivec2(resized.opaqueColor->width(), resized.opaqueColor->height()) == resized.sceneExtent &&
        resized.sceneExtent != resized.displayExtent && close(readPixels(*resized.opaqueColor).front(), options.clearColor),
        "opaque snapshot did not resize to the actual scene grid");

    // 黑色 AO 在强度 1 时应抹去环境光，直射和自发光仍各自保留。
    auto& material = base->getMeshes().front()->ensureMaterialInstance().overrides;
    require(material.set("baseColor", glm::vec3(.6f)), "invalid base color");
    require(material.set("ambient", glm::vec3(.5f)), "invalid ambient");
    const glm::vec4 zero(0.f);
    TextureDesc ao;
    ao.width = ao.height = 1;
    ao.format = TextureFormat::RGBA32_Float;
    const TextureUpload2D upload{&zero, sizeof(zero)};
    MaterialTexture aoMap(context.createTexture2D(ao, &upload));
    require(aoMap && material.set("map.occlusion", aoMap), "material AO input could not be uploaded");
    auto& direction = *scene.addDirectionalLight({0, 0, -1}, {1, 1, 1}, 0.f).getLight();
    const auto litProbe = [&](float occlusion, float intensity) {
        require(material.set("occlusionStrength", occlusion), "invalid AO strength");
        direction.intensity = intensity;
        const auto frame = capture();
        require(frame.opaqueColor != nullptr, "lighting probe could not read opaque HDR");
        return readPixels(*frame.opaqueColor)[pixelIndex(frame.sceneExtent, frame.sceneExtent / 2)];
    };
    const auto both = litProbe(0.f, 2.f);
    const auto ambient = litProbe(0.f, 0.f);
    const auto direct = litProbe(1.f, 2.f);
    const auto emission = litProbe(1.f, 0.f);
    require(close(emission, glm::vec4(baseColor, 1.f)) && close(both - ambient, direct - emission) &&
        (direct - emission).r > .25f && (ambient - emission).r > .01f, "material AO changed direct light or emission");
    std::cout << backend << " opaque HDR center=" << opaque[center].r << '/' << opaque[center].g << '/' << opaque[center].b
              << ", sorted HDR=" << splitImage[center].r << '/' << splitImage[center].g << '/' << splitImage[center].b
              << ", view depth=3, actual MSAA=" << multisample.sceneSamples
              << ", direct red=" << (direct - emission).r << ", ambient red=" << (ambient - emission).r << '\n';

    shader_test::IncludeSources sources(backend);
    // 导入三角形的每个顶点均持有两套常量 UV。直接读回插值结果，排除采样器、贴图和光照的干扰。
    sources.write("uv.vert", R"glsl(#version 420 core
layout(location = 0) in vec3 position;
layout(location = 2) in vec2 uv0;
layout(location = 5) in vec2 uv1;
layout(location = 0) out vec4 coords;
void main() {
    coords = vec4(uv0, uv1);
    gl_Position = vec4(position.xy, 0.0, 1.0);
}
)glsl");
    sources.write("uv.frag", R"glsl(#version 420 core
layout(location = 0) in vec4 coords;
layout(location = 0) out vec4 color;
layout(location = 1) out vec4 bloomMask;
void main() {
    color = coords;
    bloomMask = vec4(0.0);
}
)glsl");
    {
        const auto model = assets.loadModelAsset("tests/fixtures/two_uv.gltf");
        require(model && model->meshes.size() == 1, "two-UV mesh upload failed");
        auto resource = model->meshes.front()->resource;
        require(resource && resource->hasUV(0) && resource->hasUV(1) && !resource->hasUV(2) &&
            !geometry->resource->hasUV(0) && !geometry->resource->hasUV(1), "wrong uploaded UV capabilities");
        const ShaderHandle probe("tests/uv-input");
        assets.getShaderLibrary().registerPass(probe.name, ShaderPassType::Forward,
            {(sources.root / "uv.vert").generic_string(), (sources.root / "uv.frag").generic_string(), ""});
        auto& materialAsset = *model->meshes.front()->material;
        materialAsset.shader = probe;
        materialAsset.material.doubleSided = true;
        Scene uvScene("UV inputs");
        require(uvScene.attach(Scene::instantiateModel(*model)), "missing UV scene");
        beginFrame();
        const auto frame = renderer.renderFrame(uvScene, camera, options);
        endFrame();
        require(frame.color && frame.opaqueColor, "UV readback failed");
        const auto uv = readPixels(*frame.opaqueColor).at(pixelIndex(frame.sceneExtent, frame.sceneExtent / 2));
        std::cout << backend << " UV0/UV1=" << uv.x << '/' << uv.y << '/' << uv.z << '/' << uv.w << '\n';
        require(close(uv, glm::vec4(.125f, .25f, .625f, .75f)), "vertex layout lost a UV channel");
    }
    {
        MeshAsset mapped = quad;
        mapped.hasTexCoords = mapped.hasTexCoords1 = true;
        for (auto& vertex : mapped.vertices) {
            vertex.texCoords = {.125f, .25f};
            vertex.texCoords1 = {.625f, .5f + .5f * vertex.position.y};
        }
        const auto mappedGeometry = assets.loadProceduralMesh("opaque-color:uv-transform", mapped);
        require(mappedGeometry != nullptr, "UV transform geometry unavailable");
        auto* node = addSurface("Mapped", {0, 0, 1.5f}, {.6f, .6f}, {}, 1.f);
        auto& mesh = *node->getMeshes().front();
        mesh.source = mappedGeometry;
        auto& source = mesh.effectiveMaterialAsset()->material;
        source.ambientColor = source.diffuseColor = glm::vec3(1.f);
        const unsigned char colors[] = {255,0,0,255, 0,255,0,255, 0,0,255,0, 255,255,255,255};
        TextureDesc desc;
        desc.width = 4;
        desc.height = 1;
        desc.format = TextureFormat::RGBA8_SRGB;
        desc.sampler.minFilter = desc.sampler.magFilter = TexelFilter::Nearest;
        const TextureUpload2D data{colors, sizeof(colors)};
        source.diffuseMap = context.createTexture2D(desc, &data);
        require(source.hasDiffuseMap(), "UV preview missing image");
        const auto centerColor = [&] {
            const auto frame = capture();
            require(frame.opaqueColor != nullptr, "missing UV color");
            return glm::vec3(readPixels(*frame.opaqueColor).at(pixelIndex(frame.sceneExtent, frame.sceneExtent / 2)));
        };
        EditHistory history;
        const auto local = MaterialTarget::capture(scene, mesh, MaterialScope::Instance).value();
        MaterialUV uv;
        uv.set = 1;
        require(centerColor() == glm::vec3(1, 0, 0) &&
            editMaterial(history, scene, local, {{"uv.baseColor", uv}}) && centerColor() == glm::vec3(0, 0, 1),
            "UV1 did not change the base color sample");
        source.alphaMode = MaterialAlphaMode::Mask;
        require(centerColor() == baseColor, "UV1 discarded a different sample than the forward pass");
        // 中心插值 v 约为 0.5。先缩小到 0.25，旋转后横坐标约为 -0.25，平移后落在绿色纹素。
        uv.scale.y = .5f;
        uv.rotation = 1.57079633f;
        uv.offset.x = .625f;
        require(editMaterial(history, scene, local, {{"uv.baseColor", uv}}) && centerColor() == glm::vec3(0, 1, 0),
            "scale, rotation, translation or interpolated UV was lost");
        verifyMissingUV(assets, sources, source.diffuseMap);
        auto& missingUV = *base->getMeshes().front();
        const auto absent = MaterialTarget::capture(scene, missingUV, MaterialScope::Instance).value();
        require(!editMaterial(history, scene, absent, {{"uv.baseColor", uv}}) &&
            history.undo(scene) && centerColor() == baseColor, "missing UV accepted or failed edit changed history");
        scene.detach(node);
        std::cout << backend << " UV sampling: red, blue, cutout, transformed green, cutout after undo\n";
    }
    {
        const auto model = assets.loadModelAsset("tests/fixtures/uv_sampler.gltf");
        require(model && !model->meshes.empty(), "sampler fixture failed");
        auto& source = model->meshes.front()->material->material;
        require(source.hasDiffuseMap() && source.hasAoMap() && source.hasEmissiveMap() &&
            source.diffuseMap != source.emissiveMap && source.emissiveMap != source.aoMap &&
            source.aoMap->desc().format == TextureFormat::RGBA8_UNorm &&
            source.emissiveMap->desc().format == TextureFormat::RGBA8_SRGB, "texture variant cache collision");
        source.ambientColor = glm::vec3(1);
        source.emissiveColor = glm::vec3(0);
        source.occlusionStrength = 0;
        Scene preview("Imported sampler");
        require(preview.attach(Scene::instantiateModel(*model)), "sampler scene missing");
        const auto sample = [&] {
            beginFrame();
            const auto frame = renderer.renderFrame(preview, camera, options);
            endFrame();
            require(frame.opaqueColor != nullptr, "missing sampler HDR");
            return glm::vec3(readPixels(*frame.opaqueColor).at(pixelIndex(frame.sceneExtent, frame.sceneExtent / 2)));
        };
        // 2×2 图片源行依次为红绿、蓝白。UV1 为 (0.625,0.75)。U 钳制，V 重复。
        require(sample() == glm::vec3(1), "imported UV or nearest filtering failed");
        source.baseColorUV.offset = {.5f, .5f};
        require(sample() == glm::vec3(0, 1, 0), "independent wrap modes failed");
        // 内嵌原图由工作线程重新解析并解码。只改 U 寻址时，偏移后的采样从右上绿切到左上红。
        const auto original = source.diffuseMap;
        const auto origin = assets.textureSource(original).value();
        require(!origin.embedded.empty() && origin.digest, "missing embedded texture origin");
        TextureVariant variant{origin, true, original->desc().sampler};
        variant.sampler.addressMode = SamplerAddressMode::Repeat;
        ModelLoadQueue queue(assets, 9);
        auto ticket = queue.requestTexture(variant).value();
        std::optional<TextureCompletion> event;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!(event = queue.pollTexture()) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        require(event && event->ticket == ticket && event->status == ModelStatus::Ready &&
            event->texture && event->texture != original && assets.loadVariant(variant) == event->texture,
            "async embedded texture variant failed");
        source.diffuseMap = event->texture;
        require(sample() == glm::vec3(1, 0, 0), "async repeat U did not sample red");
        source.diffuseMap = original;
        require(sample() == glm::vec3(0, 1, 0), "sampler edit changed original");
        auto& mesh = *preview.getMeshNodes().front()->getMeshes().front();
        const auto target = MaterialTarget::capture(preview, mesh, MaterialScope::Instance).value();
        MaterialTextures textures(assets, queue);
        EditHistory history;
        require(textures.resample(preview, target, "map.baseColor", variant.sampler), "sampler command rejected");
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (textures.busy() && std::chrono::steady_clock::now() < limit) {
            textures.poll(preview, history);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require(!textures.busy() && sample() == glm::vec3(1, 0, 0) && source.diffuseMap == original &&
            history.undo(preview) && sample() == glm::vec3(0, 1, 0) && !mesh.hasMaterialOverrides(),
            "sampler command or undo changed the wrong image");
        ProjectMaterials project;
        std::stringstream file;
        require(project.bind(preview, mesh, "triangle/0", "paint", source) && history.redo(preview) &&
            project.write(file, preview, assets) && history.undo(preview) && sample() == glm::vec3(0, 1, 0) &&
            project.restore(file, preview, assets, history) && sample() == glm::vec3(1, 0, 0) &&
            !history.canUndo() && !history.canRedo(), "reopened sampler changed the preview");
        // 使用真实文件和新资产管理器重建场景，不能依赖上面的材质对象或运行时节点 ID。
        Scene saving("saving");
        ProjectDocument saved(saving, assets, "triangle");
        require(saved.attachModel(*model), "project model missing");
        auto& instance = *saving.getMeshNodes().front()->getMeshes().front();
        const auto path = std::filesystem::temp_directory_path() / (newPersistentId() + ".renderproj");
        require(instance.setMaterialOverride("map.baseColor", event->texture) && saved.save(path),
            "project texture save failed");
        AssetManager fresh(context, ".");
        Scene opened("opened");
        ProjectDocument restored(opened, fresh, "triangle");
        require(restored.open(path), "project texture reopen failed");
        std::filesystem::remove(path);
        beginFrame();
        const auto reopened = renderer.renderFrame(opened, camera, options);
        endFrame();
        require(reopened.opaqueColor && glm::vec3(readPixels(*reopened.opaqueColor).at(
            pixelIndex(reopened.sceneExtent, reopened.sceneExtent / 2))) == glm::vec3(1, 0, 0),
            "project restored the wrong image or sampler");
        std::cout << backend << " reopened project: red from restored instance sampler\n";
        std::cout << backend << " material section: original green, restored red\n";
        std::cout << backend << " sampler command: red, undo: green\n";
        std::cout << backend << " async embedded repeat U: red, original: green\n";
        std::cout << backend << " imported UV1 nearest: white, clamp U repeat V: green\n";
    }
    sources.write("slot_zero.vert", R"glsl(#version 420 core
layout(location = 0) in vec3 position;
uniform mat4 model;
uniform mat4 view;
uniform mat4 projection;
void main() { gl_Position = projection * view * model * vec4(position, 1.0); }
)glsl");
    sources.write("slot_zero.frag", R"glsl(#version 420 core
layout(location = 0) out vec4 color;
layout(location = 1) out vec4 bloomMask;
uniform sampler2D externalColor;
uniform float opacity;
void main() {
    // 材质系统不接管这个采样器，宿主的纹理槽 0 应跨复制阶段保留。
    color = vec4(texelFetch(externalColor, ivec2(0), 0).rgb, opacity);
    bloomMask = vec4(0.0, 0.0, 0.0, opacity);
}
)glsl");
    const ShaderHandle custom("tests/opaque-color/slot-zero");
    assets.getShaderLibrary().registerPass(custom.name, ShaderPassType::Forward,
        {(sources.root / "slot_zero.vert").generic_string(), (sources.root / "slot_zero.frag").generic_string(), ""});
    const auto shader = assets.getShaderLibrary().getPassStrict(custom, ShaderPassType::Forward);
    require(shader != nullptr, "custom transparent shader could not be compiled");
    shader->use();
    shader->setInt("externalColor", 0);
    nearLayer->getMeshes().front()->effectiveMaterialAsset()->shader = custom;
    const glm::vec4 hostColor(.375f, .5f, 1.25f, 1.f);
    const TextureUpload2D hostUpload{&hostColor, sizeof(hostColor)};
    const auto hostTexture = context.createTexture2D(ao, &hostUpload);
    require(hostTexture != nullptr, "custom transparent host texture could not be uploaded");
    const auto customCenter = pixelIndex(resized.sceneExtent, resized.sceneExtent / 2);
    const auto expectedCustom = glm::vec4(glm::mix(glm::mix(baseColor, farColor, .5f), glm::vec3(hostColor), .25f), 1.f);
    options.exportOpaqueColor = false;
    const auto customDefault = readPixels(*capture(hostTexture.get()).color);
    require(close(customDefault[customCenter], expectedCustom), "custom transparent baseline did not sample the host texture");
    options.exportOpaqueColor = true;
    if (failCopyDraw) {
        failCopyDraw();
        const auto fallback = capture(hostTexture.get(), 1);
        const auto failedCopyImage = readPixels(*fallback.color);
        require(!fallback.opaqueColor && std::equal(customDefault.begin(), customDefault.end(), failedCopyImage.begin(), close),
            "failed opaque copy draw changed the custom transparent sampler");
    }
    const auto customSplit = capture(hostTexture.get());
    const auto customSplitImage = readPixels(*customSplit.color);
    require(customSplit.opaqueColor && std::equal(customDefault.begin(), customDefault.end(), customSplitImage.begin(), close),
        "opaque color capture changed a custom transparent sampler on host texture slot 0");
    const auto customResult = customSplitImage[customCenter];
    std::cout << backend << " custom transparent host slot 0 HDR=" << customResult.r << '/' << customResult.g << '/' << customResult.b << '\n';
    options.exportOpaqueColor = false;
    options.screenSpaceAo.enabled = true;
    const auto customAo = capture(hostTexture.get());
    const auto customAoImage = readPixels(*customAo.color);
    require(customAo.ambientOcclusion && std::equal(customDefault.begin(), customDefault.end(), customAoImage.begin(), close),
        "SSAO leaked its sampling binding into custom transparency");
}

} // 命名空间 surface_test 结束
