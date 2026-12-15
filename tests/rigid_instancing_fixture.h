#pragma once

#include <glad.h>
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Base/Light.h>
#include <Engine/Renderer/RenderQueue.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/RHI/OpenGL/OpenGLRenderContext.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Scene/Mesh.h>
#include <Engine/Scene/SceneNode.h>
#include "../src/Example/ViewerScene.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace rigid_instancing_test {
using namespace realtimerenderingengine;

class Context final : public OpenGLRenderContext {
public:
    bool reject = false;
    unsigned rejected = 0;
    bool drawIndexedInstanced(const Geometry& geometry, std::uint32_t first, std::uint32_t count,
        std::uint32_t instances, PrimitiveTopology topology) override {
        if (reject) {
            ++rejected;
            return false;
        }
        return OpenGLRenderContext::drawIndexedInstanced(geometry, first, count, instances, topology);
    }
};

inline void verifyStateOrder() {
    // 用同一数组保证地址递增，先提交高地址材质，复现重开后堆布局改变的情况。
    auto storage = std::make_shared<std::array<MaterialAsset, 2>>();
    RenderItem distantItem, other;
    distantItem.materialAsset = std::shared_ptr<MaterialAsset>(storage, &storage->at(1));
    distantItem.cameraDistance = 3.f;
    other.materialAsset = std::shared_ptr<MaterialAsset>(storage, &storage->at(0));
    other.cameraDistance = 2.f;
    RenderItem closeItem = distantItem;
    closeItem.cameraDistance = 1.f;
    RenderQueue queue;
    queue.opaqueItems = queue.shadowCasters = {distantItem, other, closeItem};
    queue.transparentItems = {closeItem, other, distantItem};
    queue.sort();
    // 共用材质的两项保持连续。仅颜色阶段按相机距离细排，阴影保留提交顺序。
    const auto distances = [](const std::vector<RenderItem>& items) {
        return std::array<float, 3>{items.at(0).cameraDistance, items.at(1).cameraDistance, items.at(2).cameraDistance};
    };
    if (distances(queue.opaqueItems) != std::array<float, 3>{1, 3, 2} ||
        distances(queue.shadowCasters) != std::array<float, 3>{3, 1, 2} ||
        distances(queue.transparentItems) != std::array<float, 3>{3, 2, 1})
        throw std::runtime_error("render state order depends on allocation or camera");
}

inline void verify() {
    verifyStateOrder();
    Context context;
    context.windowsWidth = context.windowsHeight = 64;
    AssetManager assets(context, ".");
    Renderer renderer(context, assets);
    // 实例数组由引擎宏启用，标准深度来源仍应允许复用。自定义宏不能借用这个保证。
    auto& shaders = assets.getShaderLibrary();
    const ShaderHandle depth(ShaderLibrary::DepthOnlyShaderName());
    const auto standard = shaders.getPassStrict(depth, ShaderPassType::Shadow);
    const auto custom = shaders.getPassStrict(depth, ShaderPassType::Shadow, {"CUSTOM_DEPTH"});
    if (!standard || !custom || !shaders.standardShadowRevision(*standard) ||
        shaders.standardShadowRevision(*custom, ShaderHandle(depth.name, {"CUSTOM_DEPTH"})))
        throw std::runtime_error("unexpected depth shader provenance");
    Scene scene("Rigid instance comparison");
    Camera camera(glm::vec3(0, 0, 3));
    MeshAsset mesh;
    mesh.hasNormals = true;
    mesh.material = std::make_shared<MaterialAsset>();
    mesh.material->material.emissiveColor = glm::vec3(.25f, .5f, .75f);
    for (glm::vec3 p : {glm::vec3(-.14f, -.2f, 0), glm::vec3(.14f, -.2f, 0), glm::vec3(0, .2f, 0)}) {
        MeshVertex v{};
        v.position = p;
        v.normal = {0, 0, 1};
        mesh.vertices.push_back(v);
        mesh.localBounds.encapsulate(p);
    }
    mesh.indices = {0, 1, 2};
    std::vector<SceneNode*> nodes;
    for (float x : {0.f, -.35f, .35f, -.7f, .7f, 100.f}) {
        auto* node = attachViewerMesh(scene, assets, mesh, "test:instancing", true);
        if (!node) throw std::runtime_error("instance setup");
        node->getTransform().setLocalPosition({x, 0, 0});
        nodes.push_back(node);
    }
    // 镜像改变绕序，最远项在视锥外。中心项必须仍可按原节点拾取。
    nodes[4]->getTransform().setLocalScale({-1, 1, 1});
    auto* sun = static_cast<DirectionLight*>(scene.AddLight(LightType::Direction, {.5f, -1.f, -.5f}, glm::vec3(1), 2.f));
    sun->shadowSettings.width = sun->shadowSettings.height = 128;
    RenderFrameOptions options;
    options.exportSceneVelocity = true;
    const auto capture = [&](bool enable, bool reject) {
        options.enableInstancing = enable;
        context.reject = reject;
        renderer.releaseViewHistory(options.viewId);
        nodes[1]->getTransform().setLocalPosition({-.45f, 0, 0});
        renderer.renderFrame(scene, camera, options);
        // 只有左侧一个副本向右移动。共用首项的上一帧矩阵会在速度读回中产生差异。
        nodes[1]->getTransform().setLocalPosition({-.35f, 0, 0});
        const auto frame = renderer.renderFrame(scene, camera, options);
        const auto& stats = renderer.getRenderStats();
        if (stats.visibleItems != 5 || stats.culledItems != 1 || scene.pickObject(camera, 32, 32, 64, 64) != nodes.front())
            throw std::runtime_error("instance visibility or picking changed");
        for (auto pass : {stats.opaqueInstancing, stats.shadowInstancing, stats.surfaceInstancing}) {
            if (bool(pass.draws) != (enable && !reject) || pass.instances + pass.singles != 5 || !pass.singles)
                throw std::runtime_error("unexpected rigid instance submissions");
        }
        std::vector<glm::vec4> pixels;
        for (auto* t : {frame.color, frame.sceneVelocity, frame.sceneVelocityValidity}) {
            if (!t || t->width() != 64 || t->height() != 64) throw std::runtime_error("missing instance output");
            context.bindTexture2D(0, t);
            const auto offset = pixels.size();
            pixels.resize(offset + 64 * 64);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, pixels.data() + offset);
            if (t == frame.sceneVelocity && std::none_of(pixels.begin() + offset, pixels.end(),
                [](glm::vec4 p) { return std::abs(p.x) > .001f; })) throw std::runtime_error("instance motion missing");
        }
        return pixels;
    };
    const auto reference = capture(false, false);
    for (bool reject : {false, true}) {
        const auto actual = capture(true, reject);
        for (std::size_t i = 0; i < reference.size(); ++i) {
            if (!(glm::length(reference[i] - actual[i]) < .0001f))
                throw std::runtime_error("instance color or motion mismatch");
        }
    }
    if (!context.rejected || glGetError() != GL_NO_ERROR) throw std::runtime_error("instance fallback failed");
    // 每个节点独立写入相同的发光值。三阶段仍须发生合批，且输出与无覆盖的单绘基准一致。
    for (auto* node : nodes) {
        if (!node->getMeshes().at(0)->setMaterialOverride("emissive", mesh.material->material.emissiveColor))
            throw std::runtime_error("instance override setup failed");
    }
    const auto equivalent = capture(true, false);
    for (std::size_t i = 0; i < reference.size(); ++i)
        if (!(glm::length(reference[i] - equivalent[i]) < .0001f))
            throw std::runtime_error("equivalent instance color or motion mismatch");
}

} // 命名空间 rigid_instancing_test
