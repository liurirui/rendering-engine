#include "SceneGrade.h"

#include <Assets/ShaderLibrary.h>
#include <Renderer/RenderCommand.h>
#include <RHI/Shader.h>
#include <algorithm>
#include <cmath>

NAMESPACE_START
namespace {

constexpr std::uint32_t latticeSize = 32;
constexpr auto gradeFormat = TextureFormat::RGBA16_Float;
constexpr TextureSubresourceRange baseLevel{0, 1};

SceneGradeOptions normalizedGrade(const SceneGradeOptions& input) {
    const auto scalar = [](float value, float neutral, float lower, float upper) {
        return std::isfinite(value) ? std::clamp(value, lower, upper) : neutral;
    };
    const auto triple = [&scalar](const glm::vec3& value, float neutral, float lower, float upper) {
        return glm::vec3(scalar(value.r, neutral, lower, upper),
            scalar(value.g, neutral, lower, upper), scalar(value.b, neutral, lower, upper));
    };
    auto result = input;
    result.whiteBalance = triple(input.whiteBalance, 1.f, .25f, 4.f);
    result.contrast = scalar(input.contrast, 1.f, .25f, 2.f);
    result.shadows = triple(input.shadows, 0.f, -4.f, 4.f);
    result.midtones = triple(input.midtones, 0.f, -4.f, 4.f);
    result.highlights = triple(input.highlights, 0.f, -4.f, 4.f);
    return result;
}

} // 匿名命名空间结束

SceneGrade::SceneGrade(RenderContext& context, ShaderLibrary& shaders) : context_(context), shaders_(shaders) {}
SceneGrade::~SceneGrade() = default;

bool SceneGrade::prepareAtlas() {
    if (atlas_) return true;
    RenderTargetDesc desc;
    desc.debugName = "display/grade-atlas";
    desc.width = latticeSize * latticeSize;
    desc.height = latticeSize;
    RenderTargetColorDesc color;
    color.format = gradeFormat;
    color.sampler.minFilter = color.sampler.magFilter = TexelFilter::Linear;
    color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    desc.colors.push_back(color);
    auto target = std::make_unique<RenderTarget>(context_, desc);
    if (!target->isValid()) return false;
    atlas_ = std::move(target);
    return true;
}

bool SceneGrade::prepareVolume() {
    if (volume_) return true;
    TextureDesc desc;
    desc.debugName = "display/grade-volume";
    desc.kind = TextureKind::ThreeD;
    desc.width = desc.height = desc.depth = latticeSize;
    desc.format = gradeFormat;
    desc.usage = TextureUsage::Storage | TextureUsage::Sampled;
    desc.sampler.minFilter = desc.sampler.magFilter = TexelFilter::Linear;
    desc.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    volume_ = context_.createTexture(desc);
    return volume_ != nullptr;
}

SceneGradeInputs SceneGrade::schedule(RenderGraph& graph, const SceneGradeOptions& options, const Geometry& quad) {
    if (!options.enabled) return {};
    SceneGradeInputs result;
    const auto bake = shaders_.getPassStrict(ShaderHandle(ShaderLibrary::SceneGradeBakeShaderName()), ShaderPassType::Forward);
    if (!bake || !prepareAtlas()) return result;
    const auto effective = normalizedGrade(options);
    const auto isGray = [](glm::vec3 value) { return value.r == value.g && value.g == value.b; };
    result.preservesGray = isGray(effective.whiteBalance) && isGray(effective.shadows) &&
        isGray(effective.midtones) && isGray(effective.highlights);
    if (settings_ != effective || bakeProgram_ != bake || bakeRevision_ != bake->programRevision()) {
        atlasReady_ = volumeReady_ = false;
        settings_ = effective;
        bakeProgram_ = bake;
        bakeRevision_ = bake->programRevision();
    }
    result.atlas = atlasReady_ ? graph.importInitializedTexture("cached grade atlas", *atlas_->colorTexture()) :
        bakeAtlas(graph, effective, bake, quad);

    if (context_.computeCapabilities() && context_.supportsStorageImageFormat(gradeFormat, TextureKind::ThreeD)) {
        const auto copy = shaders_.getComputePass(ShaderHandle(ShaderLibrary::SceneGradeCopyShaderName()));
        if (copy && prepareVolume()) {
            if (copyProgram_ != copy) {
                volumeReady_ = false;
                copyProgram_ = copy;
            }
            result.volume = volumeReady_ ? graph.importInitializedTexture("cached grade volume", *volume_) :
                copyVolume(graph, result.atlas, copy);
        }
    }
    return result;
}

void SceneGrade::finish(const RenderGraph& graph, const SceneGradeInputs& inputs) {
    if (inputs.atlas.isValid()) atlasReady_ = atlasReady_ || graph.wasWritten(inputs.atlas);
    if (inputs.volume.isValid()) volumeReady_ = volumeReady_ || graph.wasWritten(inputs.volume);
}

RenderGraphResourceHandle SceneGrade::bakeAtlas(RenderGraph& graph, const SceneGradeOptions& settings,
    const std::shared_ptr<Shader>& shader, const Geometry& quad) {
    const auto output = graph.importTexture("grade atlas", *atlas_->colorTexture());
    constexpr auto name = "display/bake-grade-atlas";
    graph.addPass(name, {{output, TextureAccess::ColorAttachment}},
        [this, &quad, shader, settings, name](RenderContext* context, const RenderGraphPassInputs&) {
            if (!context->beginRendering(atlas_->framebuffer())) return RenderGraphPassResult::Failed;
            const bool drawn = runRenderCommand(name, [&] {
                GraphicsPipeline pipeline;
                pipeline.shader = shader.get();
                pipeline.rasterizationState.cullMode = CullMode::None;
                context->setDepthStencilState({false, false});
                context->bindPipeline(pipeline);
                shader->setInt("latticeSize", latticeSize);
                shader->setVec3("whiteBalance", settings.whiteBalance);
                shader->setFloat("contrast", settings.contrast);
                shader->setVec3("shadowStops", settings.shadows);
                shader->setVec3("midtoneStops", settings.midtones);
                shader->setVec3("highlightStops", settings.highlights);
                context->draw(quad, 0, 6);
            });
            const bool ended = runRenderCommand(name, [&] { context->endRendering(); });
            return context->checkErrors(name) && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    return output;
}

RenderGraphResourceHandle SceneGrade::copyVolume(RenderGraph& graph, RenderGraphResourceHandle atlas,
    const std::shared_ptr<const ComputePipeline>& pipeline) {
    const auto output = graph.importTexture("grade volume", *volume_);
    const auto local = pipeline->layout().localSize;
    std::array<std::uint32_t, 3> groups{};
    for (std::size_t axis = 0; axis < groups.size(); ++axis) groups[axis] = 1 + (latticeSize - 1) / local[axis];
    graph.addPass("display/copy-grade-volume",
        {{atlas, TextureAccess::ShaderSample}, {output, TextureAccess::StorageWrite, baseLevel}},
        [pipeline, atlas, output, groups](RenderContext* context, const RenderGraphPassInputs& inputs) {
            const auto result = context->dispatch(*pipeline, {}, groups,
                {{1, inputs.storageImage(output), {}}}, {{0, inputs.sampledTexture(atlas)}});
            return result ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    return output;
}

NAMESPACE_END
