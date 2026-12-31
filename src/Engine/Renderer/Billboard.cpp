#include <Base/Billboard.h>
#include "PostProcessRenderer.h"
#include "MeshRenderer.h"
#include "RenderCommand.h"
#include "RenderGraph/RenderGraph.h"
#include "RenderTarget.h"
#include <Assets/AssetManager.h>
#include <Base/Camera.h>
#include <RHI/Shader.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>

NAMESPACE_START
namespace {

struct Instance {
    glm::vec4 centerAngle;
    glm::vec4 velocitySoftness;
    glm::vec4 sizeAlignment;
    glm::vec4 color;
    glm::vec4 uvRect;
};

const VertexLayout layout{sizeof(Instance), {
    {1, 4, offsetof(Instance, centerAngle)}, {2, 4, offsetof(Instance, velocitySoftness)},
    {3, 4, offsetof(Instance, sizeAlignment)}, {4, 4, offsetof(Instance, color)}, {5, 4, offsetof(Instance, uvRect)}
}};

struct Visible {
    const Billboard* sprite;
    float distance;
};

// 先按视深对所有半透明实例统一排序。加法在末尾，只有相邻且同材质的实例才能合批。
std::vector<Visible> visibleSprites(const CameraView& view, const Billboards& sprites) {
    std::vector<Visible> visible;
    visible.reserve(sprites.size());
    // 只需要视深和裁剪空间的 x、y、w。按行预取，避免逐粒子执行两次完整矩阵乘法。
    const auto depthRow = -glm::transpose(view.view)[2];
    const auto clipRows = glm::transpose(view.viewProjection());
    const float nearPlane = view.projectionNear();
    const float reachX = 1.f + view.projection[0][0];
    const float reachY = 1.f + view.projection[1][1];
    for (const auto& sprite : sprites) {
        const glm::vec4 point(sprite.center, 1.f);
        const float depth = glm::dot(depthRow, point);
        const float radius = .5f * glm::length(sprite.size);
        if (!std::isfinite(depth) || !(sprite.color.a > 0.f) || !(radius > 0.f) ||
            depth + radius < nearPlane || depth - radius > Camera::farPlane) continue;
        const float w = glm::dot(clipRows[3], point);
        if (std::abs(glm::dot(clipRows[0], point)) > w + radius * reachX ||
            std::abs(glm::dot(clipRows[1], point)) > w + radius * reachY) continue;
        visible.push_back({&sprite, depth});
    }
    const auto firstAdditive = std::stable_partition(visible.begin(), visible.end(), [](const Visible& v) {
        return v.sprite->blend == BillboardBlend::Alpha;
    });
    std::stable_sort(visible.begin(), firstAdditive, [](const Visible& a, const Visible& b) {
        return a.distance > b.distance;
    });
    return visible;
}

void drawSprites(RenderContext& context, const Geometry& quad, Shader& shader, const CameraView& view,
    const Texture2D& depth, const std::vector<Visible>& visible, glm::ivec2 extent, glm::vec2 rasterOffset,
    const AnalyticFog* fog, const Precipitation& precipitation, const RenderGraphPassInputs& inputs) {
    DepthStencilState state;
    state.depthTest = state.depthWrite = false;
    context.setDepthStencilState(state);
    if (!context.bindPassTexture2D(0, depth)) throw std::runtime_error("Billboard depth binding failed.");
    std::vector<Instance> stream;
    for (size_t i = 0; i < visible.size();) {
        const bool firstBatch = i == 0;
        const auto& material = *visible[i].sprite;
        const bool additive = material.blend == BillboardBlend::Additive;
        stream.clear();
        do {
            const auto& p = *visible[i].sprite;
            if (material.blend != p.blend || material.atlas != p.atlas) break;
            stream.push_back({{p.center, p.rotation}, {p.velocity, p.softness},
                {p.size, static_cast<float>(p.alignment), p.precipitation ? 1.f : 0.f}, p.color, p.uvRect});
            ++i;
        } while (i < visible.size());

        GraphicsPipeline pipeline;
        pipeline.shader = &shader;
        pipeline.rasterizationState.cullMode = CullMode::None;
        const BlendState blend(BlendFactor::One, additive ? BlendFactor::One : BlendFactor::OneMinusSrcAlpha,
            BlendFactor::One, BlendFactor::OneMinusSrcAlpha);
        pipeline.rasterizationState.blendState.attachmentsBlendState = {{0, blend}, {1, blend}};
        context.bindPipeline(pipeline);
        if (firstBatch) precipitation.bind(context, shader, inputs, true);
        shader.setMat4("view", view.view);
        shader.setMat4("projection", view.projection);
        shader.setVec2("inverseExtent", 1.f / glm::vec2(extent));
        shader.setVec2("rasterOffset", rasterOffset);
        shader.setInt("sceneDepth", 0);
        shader.setBool("additive", additive);
        shader.setVec3("fogParameters", fog ? glm::vec3(fog->logEyeExtinction, fog->heightFalloff, fog->maxDistance) : glm::vec3(0.f));
        shader.setVec3("fogColor", fog ? fog->color : glm::vec3(0.f));
        shader.setBool("textured", bool(material.atlas));
        shader.setInt("atlas", material.atlas ? 1 : 0);
        if (material.atlas && !context.bindPassTexture2D(1, *material.atlas))
            throw std::runtime_error("Billboard atlas binding failed.");
        if (!context.drawInstanceStream(quad, layout, stream.data(), stream.size() * sizeof(Instance),
            static_cast<std::uint32_t>(stream.size())))
            throw std::runtime_error("Billboard instance stream rejected.");
    }
}

} // 匿名命名空间

RenderGraphFramebufferViews PostProcessRenderer::addBillboards(RenderGraph& graph,
    const ScenePassOutput& scene, const CameraView& view, const FrameColorCandidates& inputs,
    RenderGraphResourceHandle emission, glm::ivec2 extent, glm::vec2 rasterOffset) {
    const auto& sprites = scene.billboards;
    const auto depth = scene.singleSampleDepth;
    auto visible = visibleSprites(view, *sprites);
    if (visible.empty()) return {};
    if (!billboardQuad_) {
        constexpr float corners[] = {-1,-1, 1,-1, 1,1, -1,1};
        constexpr std::uint16_t indices[] = {0,1,2, 0,2,3};
        GeometryDesc quad;
        quad.layout = {sizeof(float) * 2, {{0, 2, 0}}};
        quad.vertexCount = 4;
        quad.indexCount = 6;
        quad.indexType = IndexType::UInt16;
        billboardQuad_ = renderContext_.createGeometry(quad, corners, indices);
    }
    auto shader = shaders_.getPassStrict(ShaderHandle("engine/billboard"), ShaderPassType::Forward);
    auto copy = shaders_.getPassStrict(ShaderHandle(std::string(ShaderLibrary::PostProcessShaderName()) + "/copy-hdr"),
        ShaderPassType::Forward);
    if (!billboardQuad_ || !shader || !copy) return {};

    // 在独立的 HDR 目标上混合。底图可能被其他阶段或下一帧引用，不允许原地修改。
    RenderTargetDesc desc;
    desc.debugName = "billboards";
    desc.width = extent.x;
    desc.height = extent.y;
    // 沿用场景已验证可混合的格式，保留只支持半精度混合的设备路径。
    const auto format = graph.getTexture(inputs.front())->desc().format;
    desc.colors.resize(emission.isValid() ? 2 : 1);
    for (auto& color : desc.colors) {
        color.format = format;
        color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    }
    const auto output = graph.createTransientFramebuffer("billboards", desc);
    std::vector<RenderGraphResourceAccess> uses{{depth, TextureAccess::ShaderSample}};
    for (const auto color : inputs) uses.push_back(RenderGraphResourceAccess::sampleIfWritten(color));
    if (emission.isValid()) uses.emplace_back(emission, TextureAccess::ShaderSample);
    for (const auto color : output.colors) uses.emplace_back(color, TextureAccess::ColorAttachment);

    const auto precipitation = scene.precipitation.surface.shelterParticles ? scene.precipitation : Precipitation{};
    precipitation.declareRead(uses);
    graph.addPass("billboards", std::move(uses), [this, &graph, output, view, shader, copy, depth, emission, extent,
        rasterOffset, inputs, sprites, precipitation, fog = scene.globalFog, status = scene.fogStatus, visible = std::move(visible)](RenderContext* ctx, const RenderGraphPassInputs& ready) {
        auto* target = graph.framebufferTarget(output.framebuffer);
        const auto background = selectSampledFrameColor(ready, inputs);
        const auto* sceneDepth = ready.sampledTexture(depth);
        if (!target || !background.texture || !sceneDepth || !ctx->beginRendering(target->framebuffer()))
            return RenderGraphPassResult::Skipped;
        const bool success = recordAndEndRendering(*ctx, "billboards", [&] {
            bindPipeline(*ctx, *copy);
            copy->setInt("background", 0);
            copy->setInt("emission", 1);
            copy->setBool("copyEmission", emission.isValid());
            copy->setVec2("rasterOffset", rasterOffset);
            copy->setVec2("colorOffset", background.handle == inputs.front() ? rasterOffset : glm::vec2(0.f));
            if (!ctx->bindPassTexture2D(0, *background.texture) ||
                (emission.isValid() && !ctx->bindPassTexture2D(1, *ready.sampledTexture(emission))))
                throw std::runtime_error("Billboard background binding failed.");
            ctx->draw(*quad_, 0, 6);
            const bool fogDrawn = status && (*status == SceneFogStatus::Analytic || *status == SceneFogStatus::Froxel);
            drawSprites(*ctx, *billboardQuad_, *shader, view, *sceneDepth, visible, extent, rasterOffset,
                fogDrawn && fog ? &*fog : nullptr, precipitation, ready);
        });
        return success ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
    });
    return output;
}

NAMESPACE_END
