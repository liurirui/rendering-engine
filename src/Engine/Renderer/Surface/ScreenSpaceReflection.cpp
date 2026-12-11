#include "ScreenSpaceReflection.h"

#include <Assets/ShaderLibrary.h>
#include <Renderer/FullscreenQuad.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <RHI/Shader.h>
#include <stdexcept>

NAMESPACE_START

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
    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = source->width;
    desc.height = source->height;
    auto& color = desc.colors.emplace_back();
    color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    const auto output = graph.createTransientFramebuffer(name, desc);
    const auto trace = output.colors.front();
    const float maxDistance = std::clamp(options.maxDistance, .1f, 80.f);
    const float thickness = std::clamp(options.thickness, .001f, 2.f);
    const float roughnessLimit = std::clamp(options.roughnessLimit, .05f, 1.f);
    graph.addPass(name, {{depthHierarchy, TextureAccess::ShaderSample}, {normalRoughness, TextureAccess::ShaderSample},
        {colorPyramid, TextureAccess::ShaderSample}, {trace, TextureAccess::ColorAttachment}},
        [this, &graph, shader, framebuffer = output.framebuffer, depthHierarchy, normalRoughness, colorPyramid,
            view, maxDistance, thickness, roughnessLimit, name](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            auto* target = graph.framebufferTarget(framebuffer);
            if (!target || !rhi->beginRendering(target->framebuffer())) return RenderGraphPassResult::Skipped;
            const bool drawn = runRenderCommand(name, [&] {
                rhi->setDepthStencilState({false, false});
                GraphicsPipeline pipeline;
                pipeline.shader = shader.get();
                pipeline.rasterizationState.cullMode = CullMode::None;
                rhi->bindPipeline(pipeline);
                const auto bind = [&](int slot, const char* uniform, RenderGraphResourceHandle handle) {
                    const auto* texture = inputs.sampledTexture(handle);
                    if (!texture || !rhi->bindPassTexture2D(slot, *texture))
                        throw std::runtime_error("Screen-space reflection could not bind its inputs.");
                    shader->setInt(uniform, slot);
                };
                bind(0, "sceneDepthHierarchy", depthHierarchy);
                bind(1, "normalRoughness", normalRoughness);
                bind(2, "opaqueRadiance", colorPyramid);
                shader->setMat4("projection", view.projection);
                shader->setMat4("inverseProjection", glm::inverse(view.projection));
                shader->setMat4("view", view.view);
                shader->setFloat("nearPlane", Camera::nearPlane);
                shader->setFloat("maxDistance", maxDistance);
                shader->setFloat("thickness", thickness);
                shader->setFloat("roughnessLimit", roughnessLimit);
                rhi->draw(*quad_, 0, 6);
            });
            const bool ended = runRenderCommand(name, [&] { rhi->endRendering(); });
            return rhi->checkErrors(name) && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    return trace;
}

NAMESPACE_END
