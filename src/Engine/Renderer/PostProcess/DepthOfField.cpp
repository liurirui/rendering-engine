#include "DepthOfField.h"

#include <Assets/ShaderLibrary.h>
#include <Base/Camera.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RenderFrameOptions.h>
#include <RHI/Shader.h>
#include <algorithm>
#include <cmath>

NAMESPACE_START
namespace {

struct Inputs {
    const char* sampler;
    RenderGraphResourceHandle handle;
};

struct LensProjection {
    glm::vec2 depth;
    glm::vec2 jitterUV;
    glm::ivec2 lensExtent;
    glm::vec2 pixelsPerDisplay;
    float focusMeters;
    float scale;
    float limit;
};

RenderGraphFramebufferViews dofTarget(RenderGraph& graph, const char* name, glm::ivec2 extent, unsigned colorCount) {
    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = extent.x;
    desc.height = extent.y;
    RenderTargetColorDesc color;
    color.format = TextureFormat::RGBA16_Float;
    color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    desc.colors.assign(colorCount, color);
    return graph.createTransientFramebuffer(name, desc);
}

void dofPass(RenderGraph& graph, const Geometry& quad, const char* name, const std::shared_ptr<Shader>& shader,
    const RenderGraphFramebufferViews& output, std::vector<Inputs> textures, const FrameColorCandidates& hdr,
    const FrameColorCoordinates& coordinates, const LensProjection& projection) {
    std::vector<RenderGraphResourceAccess> resources;
    for (const auto& input : textures) resources.emplace_back(input.handle, TextureAccess::ShaderSample);
    for (const auto handle : hdr) {
        if (handle.isValid()) resources.push_back(RenderGraphResourceAccess::sampleIfWritten(handle));
    }
    for (const auto color : output.colors) resources.emplace_back(color, TextureAccess::ColorAttachment);

    graph.addPass(name, std::move(resources),
        [&graph, &quad, name, shader, output, textures = std::move(textures), hdr, &coordinates, projection]
        (RenderContext* context, const RenderGraphPassInputs& prepared) {
            const auto scene = selectSampledFrameColor(prepared, hdr);
            if (!scene.texture && !hdr.empty()) return RenderGraphPassResult::Skipped;
            auto* target = graph.framebufferTarget(output.framebuffer);
            if (!target || !context->beginRendering(target->framebuffer())) return RenderGraphPassResult::Skipped;
            unsigned bound = 0;
            const bool drawn = runRenderCommand(name, [&] {
                GraphicsPipeline pipeline;
                pipeline.shader = shader.get();
                pipeline.rasterizationState.cullMode = CullMode::None;
                context->setDepthStencilState({false, false});
                context->bindPipeline(pipeline);
                const auto attach = [&](const char* sampler, const Texture2D* image) {
                    if (!image || !context->bindPassTexture2D(bound, *image)) return false;
                    shader->setInt(sampler, static_cast<int>(bound++));
                    return true;
                };
                for (const auto& input : textures) {
                    if (!attach(input.sampler, prepared.sampledTexture(input.handle))) return;
                }
                if (scene.texture && !attach("sceneColor", scene.texture)) return;
                if (scene.texture) {
                    shader->setVec2("projectionZ", projection.depth);
                    // 实际选择的 HDR 经过稳定重建时，将深度查询移回抖动后的场景网格。
                    const auto offset = coordinates.isStable(scene.handle) ? projection.jitterUV : glm::vec2(0.f);
                    shader->setVec2("depthOffset", offset);
                    shader->setFloat("focusMeters", projection.focusMeters);
                    shader->setFloat("lensScale", projection.scale);
                    shader->setVec2("fullExtent", glm::vec2(projection.lensExtent));
                }
                // CoC 和深度遮挡阈值保留显示像素单位，半分辨率采样位置按实际两轴单独换算。
                if (!scene.texture) shader->setVec2("pixelsPerDisplay", projection.pixelsPerDisplay);
                shader->setFloat("maxRadius", projection.limit);
                context->draw(quad, 0, 6);
            });
            const auto expectedBindings = textures.size() + (scene.texture ? 1 : 0);
            const bool boundInputs = bound == expectedBindings;
            while (bound) context->restorePassTexture2D(--bound);
            const bool ended = runRenderCommand(name, [&] { context->endRendering(); });
            if (!context->checkErrors(name) || !drawn || !ended) return RenderGraphPassResult::Failed;
            return boundInputs ? RenderGraphPassResult::Success : RenderGraphPassResult::Skipped;
        });
}

} // 匿名命名空间结束

DepthOfFieldOutput scheduleDepthOfField(RenderGraph& graph, ShaderLibrary& shaders, const Geometry& quad,
    const FrameColorCandidates& hdr, RenderGraphResourceHandle sceneDepth, const FrameColorCoordinates& coordinates,
    glm::ivec2 lensExtent, glm::ivec2 displayExtent, glm::vec2 jitterUV, const CameraView& camera, const DepthOfFieldOptions& options) {
    if (!options.enabled || !sceneDepth.isValid() || hdr.empty() || displayExtent.x <= 0 || displayExtent.y <= 0) return {};
    const float focalLength = .0005f * options.sensorHeightMm * std::abs(camera.projection[1][1]);
    if (!(std::isfinite(focalLength) && focalLength > 0.f && options.sensorHeightMm >= 4.f && options.sensorHeightMm <= 80.f &&
          std::isfinite(options.focusMeters) && options.focusMeters > (std::max)(focalLength + .001f, Camera::nearPlane) &&
          options.fNumber >= .5f && options.fNumber <= 128.f && options.maxRadiusPixels > .5f)) return {};
    const float scale = (.5f * focalLength * focalLength / (options.fNumber * (options.focusMeters - focalLength))) *
        (static_cast<float>(displayExtent.y) / (.001f * options.sensorHeightMm));
    const LensProjection projection{{camera.projection[2][2], camera.projection[3][2]}, jitterUV, lensExtent,
        glm::vec2(lensExtent) / glm::vec2(displayExtent), options.focusMeters, scale, (std::min)(options.maxRadiusPixels, 28.f)};

    const auto programs = shaders.getDepthOfFieldPrograms(options.exportCircleOfConfusion);
    if (!programs.composite) return {};

    const glm::ivec2 halfExtent = (lensExtent + 1) / 2;
    constexpr auto layersName = "post.dof.layers";
    constexpr auto expandName = "post.dof.expand-near";
    constexpr auto gatherName = "post.dof.gather";
    constexpr auto compositeName = "post.dof.composite";
    const auto layers = dofTarget(graph, layersName, halfExtent, 3);
    const auto expandedNear = dofTarget(graph, expandName, halfExtent, 2);
    const auto gather = dofTarget(graph, gatherName, halfExtent, 3);
    const auto output = dofTarget(graph, compositeName, lensExtent, programs.exportsCoc ? 2 : 1);
    dofPass(graph, quad, layersName, programs.layers, layers, {{"sceneDepth", sceneDepth}},
        hdr, coordinates, projection);
    dofPass(graph, quad, expandName, programs.expandNear, expandedNear,
        {{"nearLayer", layers.colors[0]}, {"layerDepth", layers.colors[2]}}, {}, coordinates, projection);
    dofPass(graph, quad, gatherName, programs.gather, gather, {{"expandedNear", expandedNear.colors[0]},
        {"expandedDepth", expandedNear.colors[1]}, {"farLayer", layers.colors[1]}, {"layerDepth", layers.colors[2]}},
        {}, coordinates, projection);
    dofPass(graph, quad, compositeName, programs.composite, output, {{"sceneDepth", sceneDepth},
        {"blurredNear", gather.colors[0]}, {"blurredFar", gather.colors[1]}, {"blurredDepth", gather.colors[2]}},
        hdr, coordinates, projection);

    return {output.colors.front(), programs.exportsCoc ? output.colors[1] : RenderGraphResourceHandle{}};
}

NAMESPACE_END
