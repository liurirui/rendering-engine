#include "ScreenSpaceReflection.h"

#include <Assets/ShaderLibrary.h>
#include <Renderer/FullscreenQuad.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <RHI/Shader.h>
#include <stdexcept>

NAMESPACE_START

namespace {

RenderGraphFramebufferViews makeReflectionTarget(RenderGraph& graph, const char* name, const TextureDesc& source) {
    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = source.width;
    desc.height = source.height;
    auto& color = desc.colors.emplace_back();
    color.sampler.minFilter = color.sampler.magFilter = TexelFilter::Nearest;
    color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    return graph.createTransientFramebuffer(name, desc);
}

void bindReflectionTexture(RenderContext& rhi, Shader& shader, const RenderGraphPassInputs& inputs,
    RenderGraphResourceHandle handle, const char* uniform, int slot) {
    const auto* texture = inputs.sampledTexture(handle);
    if (!texture || !rhi.bindPassTexture2D(slot, *texture))
        throw std::runtime_error("Screen-space reflection could not bind its inputs.");
    shader.setInt(uniform, slot);
}

template<class BindInputs>
RenderGraphPassResult drawReflectionPass(RenderContext& rhi, RenderTarget* target, const Geometry& quad, Shader& shader,
    const char* name, BindInputs&& bindInputs) {
    if (!target || !rhi.beginRendering(target->framebuffer())) return RenderGraphPassResult::Skipped;
    const bool drawn = runRenderCommand(name, [&] {
        rhi.setDepthStencilState({false, false});
        GraphicsPipeline pipeline;
        pipeline.shader = &shader;
        pipeline.rasterizationState.cullMode = CullMode::None;
        rhi.bindPipeline(pipeline);
        bindInputs();
        rhi.draw(quad, 0, 6);
    });
    const bool ended = runRenderCommand(name, [&] { rhi.endRendering(); });
    return rhi.checkErrors(name) && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
}

}

RenderGraphResourceHandle ScreenSpaceReflection::addTrace(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
    RenderGraphResourceHandle opaqueColor, RenderGraphResourceHandle depthHierarchy, RenderGraphResourceHandle normalRoughness,
    const CameraView& view, const ScreenSpaceReflectionOptions& options) {
    const auto source = graph.textureDescription(opaqueColor);
    if (!source || !depthHierarchy.isValid() || !normalRoughness.isValid()) return {};
    const auto shader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::ScreenSpaceReflectionShaderName()), ShaderPassType::Forward);
    if (!shader) return {};
    if (!quad_) quad_ = createFullscreenQuad(context);
    if (!quad_) return {};
    const auto colorPyramid = colorPyramid_.addPasses(graph, context, shaders, opaqueColor, view.projection);
    if (!colorPyramid.isValid()) return {};

    constexpr auto name = "scene/ssr-trace";
    const auto output = makeReflectionTarget(graph, name, *source);
    const auto trace = output.colors.front();
    const float maxDistance = std::clamp(options.maxDistance, .1f, 80.f);
    const float thickness = std::clamp(options.thickness, .001f, 2.f);
    const float roughnessLimit = std::clamp(options.roughnessLimit, .05f, 1.f);
    graph.addPass(name, {{depthHierarchy, TextureAccess::ShaderSample}, {normalRoughness, TextureAccess::ShaderSample},
        {colorPyramid, TextureAccess::ShaderSample}, {trace, TextureAccess::ColorAttachment}},
        [this, &graph, shader, framebuffer = output.framebuffer, depthHierarchy, normalRoughness, colorPyramid,
            view, maxDistance, thickness, roughnessLimit, name](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            return drawReflectionPass(*rhi, graph.framebufferTarget(framebuffer), *quad_, *shader, name, [&] {
                bindReflectionTexture(*rhi, *shader, inputs, depthHierarchy, "sceneDepthHierarchy", 0);
                bindReflectionTexture(*rhi, *shader, inputs, normalRoughness, "normalRoughness", 1);
                bindReflectionTexture(*rhi, *shader, inputs, colorPyramid, "opaqueRadiance", 2);
                shader->setMat4("projection", view.projection);
                shader->setMat4("inverseProjection", glm::inverse(view.projection));
                shader->setMat4("view", view.view);
                shader->setFloat("nearPlane", Camera::nearPlane);
                shader->setFloat("maxDistance", maxDistance);
                shader->setFloat("thickness", thickness);
                shader->setFloat("roughnessLimit", roughnessLimit);
            });
        });
    return trace;
}

RenderGraphResourceHandle ScreenSpaceReflection::addComposite(RenderGraph& graph, ShaderLibrary& shaders,
    RenderGraphResourceHandle opaqueColor, RenderGraphResourceHandle trace, const SceneReflectionTerms& surface) {
    const auto source = graph.textureDescription(opaqueColor);
    if (!source || !trace.isValid() || !surface.probeSpecular.isValid() || !surface.response.isValid() || !quad_) return {};
    const auto shader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::ScreenSpaceReflectionCompositeShaderName()), ShaderPassType::Forward);
    if (!shader) return {};
    constexpr auto name = "scene/ssr-composite";
    const auto output = makeReflectionTarget(graph, name, *source);
    graph.addPass(name, {{opaqueColor, TextureAccess::ShaderSample}, {trace, TextureAccess::ShaderSample},
        {surface.probeSpecular, TextureAccess::ShaderSample}, {surface.response, TextureAccess::ShaderSample},
        {output.colors.front(), TextureAccess::ColorAttachment}},
        [this, &graph, shader, framebuffer = output.framebuffer, opaqueColor, trace, surface, name](RenderContext* rhi,
            const RenderGraphPassInputs& inputs) {
            return drawReflectionPass(*rhi, graph.framebufferTarget(framebuffer), *quad_, *shader, name, [&] {
                bindReflectionTexture(*rhi, *shader, inputs, opaqueColor, "opaqueColor", 0);
                bindReflectionTexture(*rhi, *shader, inputs, trace, "trace", 1);
                bindReflectionTexture(*rhi, *shader, inputs, surface.probeSpecular, "probeSpecular", 2);
                bindReflectionTexture(*rhi, *shader, inputs, surface.response, "reflectionResponse", 3);
            });
        });
    return output.colors.front();
}

NAMESPACE_END
