#pragma once

#include <glad.h>
#include "mesh_upload_fixture.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Renderer/RenderGraph/RenderGraph.h>
#include <Engine/Renderer/RenderQueue.h>
#include <Engine/Renderer/RenderTargetPool.h>
#include <Engine/Renderer/Surface/SceneVelocityPass.h>
#include <Engine/RHI/OpenGL/OpenGLRenderContext.h>
#include <Engine/RHI/Shader.h>
#include <string>
#include <vector>
#include <stdexcept>

namespace velocity_binding_test {
using namespace realtimerenderingengine;

class Context final : public OpenGLRenderContext {
public:
    unsigned fullBindings = 0;
    void bindTexture(std::uint32_t slot, const Texture2D* texture, TextureKind kind) override {
        // 高度图是完整材质路径的最后一个常规槽，速度快速路径不应触及。
        if (slot == 11) ++fullBindings;
        OpenGLRenderContext::bindTexture(slot, texture, kind);
    }
};

inline void verify() {
    Context context;
    context.windowsWidth = context.windowsHeight = 64;
    AssetManager assets(context, ".");
    auto& shaders = assets.getShaderLibrary();
    RenderTargetPool pool(context);
    MeshAsset mesh;
    mesh.hasNormals = true;
    // 两条直角边分别沿像素行和列，取样点在三角形内部，远离光栅边界。
    for (glm::vec3 p : {glm::vec3(-.125f, -.25f, 0), glm::vec3(.125f, -.25f, 0), glm::vec3(-.125f, .25f, 0)}) {
        MeshVertex vertex{};
        vertex.position = p;
        vertex.normal = {0, 0, 1};
        mesh.vertices.push_back(vertex);
        mesh.localBounds.encapsulate(p);
    }
    mesh.indices = {0, 1, 2};
    auto geometry = mesh_test::upload(assets, "tests:velocity-binding", mesh);
    if (!geometry) throw std::runtime_error("velocity geometry missing");

    // 同一个全丢弃遮罩夹着两个不同材质的刚体，后四项分别隔离历史、双面和绕序。
    auto mask = std::make_shared<Material>();
    mask->alphaMode = MaterialAlphaMode::Mask;
    mask->opacity = 0.f;
    mask->alphaCutoff = .5f;
    // 让相邻的完整材质绑定确实需要切换高度图。空槽可复用，不能用它统计逐材质提交。
    const auto firstMap = assets.loadTexture2D("resources/textures/wood.png", false);
    const auto secondMap = assets.loadTexture2D("resources/textures/wood.png", true);
    if (!firstMap || !secondMap || firstMap == secondMap) throw std::runtime_error("velocity test maps missing");
    auto queue = std::make_shared<RenderQueue>();
    queue->enableInstancing = true;
    for (int i = 0; i < 8; ++i) {
        queue->opaqueOrder.push_back(queue->items.size());
        auto& item = queue->items.emplace_back();
        item.meshResource = geometry;
        item.range = {0, 3};
        auto material = std::make_shared<Material>();
        material->roughness = .1f * i;
        material->heightMap = i % 2 ? firstMap : secondMap;
        material->doubleSided = i >= 6;
        item.material = i == 0 || i == 3 ? mask : material;
        item.worldMatrix[3].x = -.875f + .25f * i;
        if (i == 7) item.worldMatrix[0].x = -1.f;
        if (i != 4) {
            item.previousWorldMatrix = item.worldMatrix;
            (*item.previousWorldMatrix)[3].x -= i % 2 ? .125f : -.125f;
        }
    }

    const ShaderHandle standard(ShaderLibrary::DefaultLitShaderName());
    const ShaderHandle custom(standard.name, {"TEST_VELOCITY_CUSTOM"});
    const auto capture = [&](const ShaderHandle& handle, bool fast, bool withPrevious = true) {
        std::uint64_t revision = 0;
        auto program = shaders.getSurfaceVariant(handle, SurfaceShaderVariant::RigidVelocity, nullptr, &revision);
        if (!program || bool(revision) != fast) throw std::runtime_error("velocity source provenance mismatch");
        for (auto& item : queue->items) item.shaderSelection = std::make_shared<ShaderHandle>(handle);
        queue->executionStats = std::make_shared<RenderStats>();
        RenderGraph graph(&pool);
        const CameraView view{};
        auto out = addSceneVelocityPass(graph, shaders, queue, {64, 64}, view, view,
            withPrevious ? std::optional<CameraView>(view) : std::nullopt, true, 0.f);
        if (!out.hasPreviousDepth) throw std::runtime_error("velocity lost previous depth");
        const auto speed = graph.exportTexture("speed", {out.velocity});
        const auto valid = graph.exportTexture("valid", {out.validity});
        context.fullBindings = 0;
        context.beginDrawStatistics();
        if (!graph.executeForOutputs(&context) || graph.stats().failedPassCount || graph.stats().skippedPassCount)
            throw std::runtime_error("velocity graph failed");
        const bool clearOnly = fast && !withPrevious;
        const auto calls = context.endDrawStatistics().calls;
        if (calls != (clearOnly ? 0u : fast ? 7u : 8u))
            throw std::runtime_error("unexpected velocity draw count");
        const auto& stats = queue->executionStats->surfaceInstancing;
        if (clearOnly) {
            if (context.fullBindings || stats.instances || stats.singles)
                throw std::runtime_error("clear-only velocity processed materials");
        } else if (stats.instances != (fast ? 2u : 0u) || stats.singles != (fast ? 6u : 8u) ||
            context.fullBindings != (fast ? 2u : 8u)) throw std::runtime_error("velocity binding count mismatch");

        std::vector<glm::vec4> pixels(2 * 64 * 64);
        std::size_t offset = 0;
        for (auto target : {speed, valid}) {
            const auto* texture = graph.exportedTexture(target);
            if (!texture) throw std::runtime_error("velocity export missing");
            context.bindTexture2D(0, texture);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, pixels.data() + offset);
            offset += 64 * 64;
        }
        // 单位投影下，屏幕位移是模型位移的一半。遮罩和无前姿态项必须没有有效位。
        for (int i = 0; i < 8; ++i) {
            const auto sample = 30 * 64 + 3 + 8 * i;
            const bool visible = withPrevious && i != 0 && i != 3 && i != 4;
            const float expected = visible ? (i % 2 ? .0625f : -.0625f) : 0.f;
            const auto& validity = pixels[sample + 64 * 64];
            const auto& velocity = pixels[sample];
            if (validity.r != (visible ? 1.f : 0.f) || velocity.r != expected || velocity.g != 0.f)
                throw std::runtime_error(std::string(fast ? "standard" : "custom") +
                    " velocity mismatch item=" + std::to_string(i) + " valid=" + std::to_string(validity.r) +
                    " xy=" + std::to_string(velocity.r) + "," + std::to_string(velocity.g) +
                    " expectedX=" + std::to_string(expected));
        }
        return pixels;
    };
    const auto reference = capture(custom, false);
    if (capture(standard, true) != reference || glGetError() != GL_NO_ERROR)
        throw std::runtime_error("velocity attachments changed");

    // 复用写有运动的池内目标，检查清屏路径的全部像素与逐件绘制一致。
    const auto cleared = capture(standard, true, false);
    if (cleared != capture(custom, false, false) || capture(standard, true) != reference)
        throw std::runtime_error("velocity reset or recovery changed attachments");

    // 直接替换程序会绕过文件热重载，原有版次凭据必须失效。
    auto replaced = shaders.getRigidVelocityVariant(standard);
    std::uint64_t revision = 1;
    if (!replaced || !replaced->compileAndReplace("#version 420 core\nvoid main(){gl_Position=vec4(0,0,0,1);}",
        "#version 420 core\nout vec4 color; void main(){color=vec4(1);}") ||
        !shaders.getSurfaceVariant(standard, SurfaceShaderVariant::RigidVelocity, nullptr, &revision) || revision)
        throw std::runtime_error("velocity replacement retained standard revision");
}

} // 命名空间 velocity_binding_test
