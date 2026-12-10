#include "SceneHistory.h"
#include <Assets/ShaderLibrary.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/FullscreenQuad.h>
#include <RHI/Shader.h>

NAMESPACE_START

template<typename BindInputs>
static RenderGraphPassResult drawHistoryPass(RenderContext& context, RenderTarget& target, Shader& shader,
    Geometry& quad, const char* label, BindInputs bindInputs) {
    if (!context.beginRendering(target.framebuffer())) return RenderGraphPassResult::Skipped;
    const bool drawn = runRenderCommand(label, [&] {
        DepthStencilState state;
        state.depthTest = state.depthWrite = false;
        context.setDepthStencilState(state);
        GraphicsPipeline pipeline;
        pipeline.shader = &shader;
        pipeline.rasterizationState.cullMode = CullMode::None;
        context.bindPipeline(pipeline);
        bindInputs();
        context.draw(quad, 0, 6);
    });
    const bool ended = runRenderCommand(label, [&] { context.endRendering(); });
    return context.checkErrors(label) && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
}

RenderGraphResourceHandle SceneHistoryCapture::addPass(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
    SceneHistoryTargets& history, RenderGraphResourceHandle color, RenderGraphResourceHandle depth,
    glm::ivec2 extent, glm::vec2 jitterPixels, const glm::mat4& projection) {
    auto shader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::SceneHistoryShaderName()), ShaderPassType::Forward);
    if (!shader) return {};
    if (!quad_) quad_ = createFullscreenQuad(context);
    if (!quad_) return {};

    auto& writeTarget = history.targets[history.writeIndex];
    if (!writeTarget) {
        RenderTargetDesc desc;
        desc.debugName = "temporal/scene-history";
        desc.width = extent.x;
        desc.height = extent.y;
        auto& attachment = desc.colors.emplace_back();
        attachment.format = TextureFormat::RGBA32_Float;
        attachment.sampler.addressMode = SamplerAddressMode::ClampToEdge;
        auto target = std::make_unique<RenderTarget>(context, desc);
        if (!target->isValid()) return {};
        writeTarget = std::move(target);
    }
    const auto output = graph.importTexture("temporal scene history", *writeTarget->colorTexture());
    graph.addPass("temporal scene history", {{color, TextureAccess::ShaderSample}, {depth, TextureAccess::ShaderSample},
        {output, TextureAccess::ColorAttachment}}, [shader, color, depth, target = writeTarget.get(), geometry = quad_.get(),
            jitterUV = jitterPixels / glm::vec2(extent), inverseProjection = glm::inverse(projection)]
            (RenderContext* context, const RenderGraphPassInputs& inputs) {
        return drawHistoryPass(*context, *target, *shader, *geometry, "scene history capture", [&] {
            shader->setVec2("jitterUV", jitterUV.x, jitterUV.y);
            shader->setMat4("inverseProjection", inverseProjection);
            shader->setInt("sceneColor", 0);
            shader->setInt("sceneDepth", 1);
            context->bindTexture2D(0, inputs.sampledTexture(color));
            context->bindTexture2D(1, inputs.sampledTexture(depth));
        });
    });
    return output;
}

static RenderGraphFramebufferViews createHistoryOutput(RenderGraph& graph, const char* name, glm::ivec2 extent) {
    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = extent.x;
    desc.height = extent.y;
    auto& attachment = desc.colors.emplace_back();
    attachment.format = TextureFormat::RGBA32_Float;
    attachment.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    return graph.createTransientFramebuffer(name, desc);
}

ReprojectionExports SceneHistoryCapture::addReprojection(RenderGraph& graph, ShaderLibrary& shaders,
    const Texture2D& previous, RenderGraphResourceHandle current, RenderGraphResourceHandle velocity,
    RenderGraphResourceHandle validity, glm::vec2 jitterPixels, bool hasPreviousDepth, bool clipColors) {
    auto shader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::HistoryReprojectionShaderName()), ShaderPassType::Forward);
    if (!shader || !quad_) return {};
    const glm::ivec2 extent(previous.width(), previous.height());
    const auto output = createHistoryOutput(graph, "temporal/reprojection", extent);
    const auto past = graph.importInitializedTexture("previous stable scene history", previous);
    graph.addPass("history reprojection", {{current, TextureAccess::ShaderSample}, {past, TextureAccess::ShaderSample},
        {velocity, TextureAccess::ShaderSample}, {validity, TextureAccess::ShaderSample}, {output.colors.front(), TextureAccess::ColorAttachment}},
        [this, &graph, framebuffer = output.framebuffer, shader, current, past, velocity, validity,
            jitterUV = jitterPixels / glm::vec2(extent)](RenderContext* context, const RenderGraphPassInputs& inputs) {
            auto* target = graph.framebufferTarget(framebuffer);
            if (!target) return RenderGraphPassResult::Skipped;
            return drawHistoryPass(*context, *target, *shader, *quad_, "history reprojection", [&] {
                shader->setVec2("jitterUV", jitterUV.x, jitterUV.y);
                shader->setInt("currentHistory", 0);
                shader->setInt("previousHistory", 1);
                shader->setInt("velocity", 2);
                shader->setInt("validity", 3);
                context->bindTexture2D(0, inputs.sampledTexture(current));
                context->bindTexture2D(1, inputs.sampledTexture(past));
                context->bindTexture2D(2, inputs.sampledTexture(velocity));
                context->bindTexture2D(3, inputs.sampledTexture(validity));
            });
        });
    const auto raw = output.colors.front();
    ReprojectionExports exports{graph.exportTexture("reprojected scene history", {raw})};
    if (!hasPreviousDepth) return exports;
    const auto validated = addFilter(graph, shaders, Filter::DepthTest, raw, validity, extent, jitterPixels);
    if (!validated.isValid()) return exports;
    exports.depthValidated = graph.exportTexture("depth validated scene history", {validated});
    if (clipColors) {
        const auto clipped = addFilter(graph, shaders, Filter::ColorClip, validated, current, extent, jitterPixels);
        if (clipped.isValid()) exports.colorClipped = graph.exportTexture("color clipped scene history", {clipped});
    }
    return exports;
}

RenderGraphResourceHandle SceneHistoryCapture::addFilter(RenderGraph& graph, ShaderLibrary& shaders, Filter filter,
    RenderGraphResourceHandle history, RenderGraphResourceHandle reference, glm::ivec2 extent, glm::vec2 jitterPixels) {
    const bool depthTest = filter == Filter::DepthTest;
    const char* name = depthTest ? "temporal/depth-test" : "temporal/color-clip";
    auto shader = shaders.getPassStrict(ShaderHandle(depthTest ? ShaderLibrary::HistoryDepthTestShaderName() :
        ShaderLibrary::HistoryColorClipShaderName()), ShaderPassType::Forward);
    if (!shader) return {};
    const auto output = createHistoryOutput(graph, name, extent);
    graph.addPass(name, {{history, TextureAccess::ShaderSample}, {reference, TextureAccess::ShaderSample},
        {output.colors.front(), TextureAccess::ColorAttachment}}, [this, &graph, framebuffer = output.framebuffer, shader,
            name, depthTest, history, reference, jitterUV = jitterPixels / glm::vec2(extent)](RenderContext* context, const RenderGraphPassInputs& inputs) {
            auto* target = graph.framebufferTarget(framebuffer);
            if (!target) return RenderGraphPassResult::Skipped;
            return drawHistoryPass(*context, *target, *shader, *quad_, name, [&] {
                if (depthTest) shader->setVec2("jitterUV", jitterUV.x, jitterUV.y);
                shader->setInt(depthTest ? "reprojectedHistory" : "validatedHistory", 0);
                shader->setInt(depthTest ? "validityDepth" : "currentHistory", 1);
                context->bindTexture2D(0, inputs.sampledTexture(history));
                context->bindTexture2D(1, inputs.sampledTexture(reference));
            });
        });
    return output.colors.front();
}

NAMESPACE_END
