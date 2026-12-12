#include "DisplayRenderer.h"
#include <Assets/AssetManager.h>
#include <Assets/ShaderLibrary.h>
#include <Renderer/FullscreenQuad.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RenderFrameOptions.h>
#include <RHI/Shader.h>
#include <array>
#include <cmath>

namespace realtimerenderingengine {

DisplayRenderer::DisplayRenderer(RenderContext& context, AssetManager& assets)
    : context_(context), assets_(assets), shaders_(assets.getShaderLibrary()), sceneGrade_(context, shaders_) {}

DisplayRenderer::~DisplayRenderer() = default;

FrameColorCandidates DisplayRenderer::render(RenderGraph& graph, const FrameColorCandidates& hdr,
    int width, int height, const DisplayOptions& options) {
    return render(graph, hdr, width, height, options, {});
}

FrameColorCandidates DisplayRenderer::render(RenderGraph& graph, const FrameColorCandidates& hdr,
    int width, int height, const DisplayOptions& options, RenderGraphResourceHandle exposureState, float timeSeconds) {
    sampledExposureState_ = false;
    gradeInputs_ = {};
    lensOutput_ = {};
    lensRemapsCoordinates_ = false;
    appliedSceneGrade_ = options.enabled && options.grade.enabled ? SceneGradeStatus::Unavailable : SceneGradeStatus::Off;
    if (!options.enabled || hdr.empty() || !hdr.front().isValid()) return {};
    if (!quad_) quad_ = createFullscreenQuad(context_);
    if (!quad_) return {};
    gradeInputs_ = sceneGrade_.schedule(graph, options.grade, *quad_);

    const auto setToneCurve = [exposure = options.effectiveExposure(), curve = options.toneCurve,
                               whitePoint = options.effectiveFilmicWhite()](Shader& shader, const Texture2D&, const RenderGraphPassInputs&) {
        shader.setFloat("exposure", exposure);
        shader.setBool("useFilmicCurve", curve == ToneCurve::Filmic);
        shader.setFloat("filmicWhitePoint", whitePoint);
    };
    const auto toneMap = addPass(graph, hdr, width, height, "display/tone-map", ShaderHandle(ShaderLibrary::ToneMapShaderName()),
        setToneCurve, {}, TextureFormat::RGBA16_Float, exposureState, gradeInputs_);
    if (!toneMap.isValid()) return {};

    FrameColorCandidates outputs{toneMap};
    if (options.antiAliasing == DisplayAntiAliasing::FXAA) {
        const auto fxaa = addPass(graph, {toneMap}, width, height, "display/fxaa", ShaderHandle(ShaderLibrary::FxaaShaderName()),
            [quality = options.fxaaQuality](Shader& shader, const Texture2D& input, const RenderGraphPassInputs&) {
                shader.setVec2("pixelSize", 1.0f / input.width(), 1.0f / input.height());
                shader.setInt("fxaaLowQuality", quality == FxaaQuality::Low ? 1 : 0);
            });
        if (fxaa.isValid()) outputs.push_back(fxaa);
    } else if (options.antiAliasing == DisplayAntiAliasing::SMAA) {
        const auto smaa = addSmaa(graph, toneMap, width, height, options.smaaView);
        if (smaa.isValid()) outputs.push_back(smaa);
    }
    if (options.lens.enabled) {
        const auto finiteRange = [](float value, float low, float high, float fallback) {
            return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
        };
        const auto& lens = options.lens;
        const glm::vec3 optics{finiteRange(lens.distortion, -.25f, .25f, 0.f),
            finiteRange(lens.chromaticAberration, 0.f, .1f, 0.f), finiteRange(lens.zoom, 1.f, 2.f, 1.f)};
        const glm::vec3 finish{finiteRange(lens.vignette, 0.f, 1.f, 0.f),
            finiteRange(lens.vignetteRadius, 0.f, 8.f, .65f), finiteRange(lens.grain, 0.f, .25f, 0.f)};
        lensRemapsCoordinates_ = optics != glm::vec3(0.f, 0.f, 1.f);
        if (lensRemapsCoordinates_ || finish.x > 0.f || finish.z > 0.f) {
            const int seed = static_cast<int>(std::floor(finiteRange(timeSeconds, 0.f, 1e7f, 0.f) * 60.f));
            lensOutput_ = addPass(graph, outputs, width, height, "display/lens", ShaderHandle(ShaderLibrary::DisplayLensShaderName()),
                [optics, finish, seed, aspect = float(width) / float(height)]
                (Shader& shader, const Texture2D&, const RenderGraphPassInputs&) {
                    shader.setVec3("optics", optics);
                    shader.setVec3("finish", finish);
                    shader.setFloat("imageAspect", aspect);
                    shader.setInt("grainSeed", seed);
                });
            if (lensOutput_.isValid()) outputs.push_back(lensOutput_);
        }
    }
    return outputs;
}

bool DisplayRenderer::loadSmaaLookups() {
    if (!smaaArea_ || !smaaSearch_) {
        if (std::chrono::steady_clock::now() < retrySmaaLookupsAt_) return false;
        if (!smaaArea_) smaaArea_ = assets_.loadTexture2D("resources/shaders/third_party/smaa/AreaTex.png");
        if (!smaaSearch_) smaaSearch_ = assets_.loadTexture2D("resources/shaders/third_party/smaa/SearchTex.png");
        retrySmaaLookupsAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    }
    return smaaArea_ && smaaArea_->width() == 160 && smaaArea_->height() == 560 &&
        smaaSearch_ && smaaSearch_->width() == 64 && smaaSearch_->height() == 16;
}

RenderGraphResourceHandle DisplayRenderer::addSmaa(RenderGraph& graph, RenderGraphResourceHandle color,
    int width, int height, SmaaView view) {
    if (view != SmaaView::Edges && !loadSmaaLookups()) return {};
    const auto smaaShader = [](const char* define) { return ShaderHandle(ShaderLibrary::SmaaShaderName(), {define}); };
    const auto bindExtent = [](Shader& shader, const Texture2D& input, const RenderGraphPassInputs&) {
        shader.setVec2("targetExtent", static_cast<float>(input.width()), static_cast<float>(input.height()));
    };
    const auto edges = addPass(graph, {color}, width, height, "display/smaa-edges",
        smaaShader("ENGINE_SMAA_EDGES"), bindExtent, {}, TextureFormat::RG16_Float);
    if (!edges.isValid()) return {};
    if (view == SmaaView::Edges) {
        return addPass(graph, {edges}, width, height, "display/smaa-edge-view",
            smaaShader("ENGINE_SMAA_EDGE_VIEW"), bindExtent);
    }

    const auto area = graph.importInitializedTexture("smaa.area", *smaaArea_);
    const auto search = graph.importInitializedTexture("smaa.search", *smaaSearch_);
    const auto weights = addPass(graph, {edges}, width, height, "display/smaa-weights",
        smaaShader("ENGINE_SMAA_WEIGHTS"), [this, area, search, bindExtent]
        (Shader& shader, const Texture2D& input, const RenderGraphPassInputs& prepared) {
            bindExtent(shader, input, prepared);
            shader.setInt("areaTexture", 1);
            shader.setInt("searchTexture", 2);
            context_.bindTexture2D(1, prepared.sampledTexture(area));
            context_.bindTexture2D(2, prepared.sampledTexture(search));
        }, {{area, TextureAccess::ShaderSample}, {search, TextureAccess::ShaderSample}});
    if (!weights.isValid()) return {};
    if (view == SmaaView::Weights) {
        return addPass(graph, {weights}, width, height, "display/smaa-weight-view",
            smaaShader("ENGINE_SMAA_WEIGHT_VIEW"), bindExtent);
    }
    return addPass(graph, {color}, width, height, "display/smaa",
        ShaderHandle(ShaderLibrary::SmaaShaderName()), [this, weights, bindExtent]
        (Shader& shader, const Texture2D& input, const RenderGraphPassInputs& prepared) {
            bindExtent(shader, input, prepared);
            shader.setInt("blendTexture", 1);
            context_.bindTexture2D(1, prepared.sampledTexture(weights));
        }, {{weights, TextureAccess::ShaderSample}});
}

RenderGraphResourceHandle DisplayRenderer::addPass(RenderGraph& graph, const FrameColorCandidates& inputs,
    int width, int height, const char* name, const ShaderHandle& technique,
    const std::function<void(Shader&, const Texture2D&, const RenderGraphPassInputs&)>& setParameters,
    std::vector<RenderGraphResourceAccess> resources, TextureFormat colorFormat, RenderGraphResourceHandle exposureState,
    const SceneGradeInputs& grade) {
    struct ProgramPair { std::shared_ptr<Shader> fixed, exposure; };
    const auto loadPrograms = [&](const char* gradeDefine) {
        auto variant = technique;
        if (gradeDefine) variant.defines.emplace_back(gradeDefine);
        ProgramPair pair;
        const auto loadVariant = [&] {
            return gradeDefine ? shaders_.getSceneGradeToneMap(variant) : shaders_.getPassStrict(variant, ShaderPassType::Forward);
        };
        pair.fixed = loadVariant();
        if (pair.fixed && exposureState.isValid()) {
            variant.defines.emplace_back("ENGINE_AUTO_EXPOSURE");
            pair.exposure = loadVariant();
        }
        return pair;
    };
    const auto plain = loadPrograms(nullptr);
    if (!plain.fixed) return {};
    const auto atlas = grade.atlas.isValid() ? loadPrograms("ENGINE_GRADE_ATLAS") : ProgramPair{};
    const auto volume = grade.volume.isValid() ? loadPrograms("ENGINE_GRADE_VOLUME") : ProgramPair{};
    if (plain.exposure || atlas.exposure || volume.exposure)
        resources.push_back(RenderGraphResourceAccess::sampleIfWritten(exposureState));
    if (atlas.fixed) resources.push_back(RenderGraphResourceAccess::sampleIfAvailable(grade.atlas));
    if (volume.fixed) resources.push_back(RenderGraphResourceAccess::sampleIfAvailable(grade.volume));

    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = width;
    desc.height = height;
    RenderTargetColorDesc color;
    color.format = colorFormat;
    color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    desc.colors.push_back(color);
    const auto output = graph.createTransientFramebuffer(name, desc);
    for (const auto candidate : inputs) resources.push_back(RenderGraphResourceAccess::sampleIfWritten(candidate));
    resources.emplace_back(output.colors.front(), TextureAccess::ColorAttachment);

    graph.addPass(name, std::move(resources),
        [this, &graph, inputs, framebuffer = output.framebuffer, plain, atlas, volume, exposureState, grade, name, setParameters]
        (RenderContext* context, const RenderGraphPassInputs& passInputs) {
            const auto* input = resolveSampledFrameColor(passInputs, inputs);
            auto* target = graph.framebufferTarget(framebuffer);
            if (!input || !target || !context->beginRendering(target->framebuffer())) return RenderGraphPassResult::Skipped;
            const auto* lut = passInputs.sampledTexture(grade.volume);
            const bool useVolume = lut && context->bindPassTexture3D(2, *lut);
            const auto* tiles = useVolume ? nullptr : passInputs.sampledTexture(grade.atlas);
            const bool useAtlas = tiles && context->bindPassTexture2D(2, *tiles);
            const auto& programs = useVolume ? volume : (useAtlas ? atlas : plain);
            const auto* state = programs.exposure ? passInputs.sampledTexture(exposureState) : nullptr;
            // 可选输入只在实际可采样时借槽。回退程序省去对应采样器和绑定。
            const bool useExposure = state && context->bindPassTexture2D(1, *state);
            const auto& shader = useExposure ? programs.exposure : programs.fixed;
            const bool drawn = runRenderCommand(name, [&] {
                DepthStencilState depth;
                depth.depthTest = depth.depthWrite = false;
                context->setDepthStencilState(depth);
                GraphicsPipeline pipeline;
                pipeline.shader = shader.get();
                pipeline.rasterizationState.cullMode = CullMode::None;
                context->bindPipeline(pipeline);
                shader->setInt("screenTexture", 0);
                if (useExposure) shader->setInt("exposureState", 1);
                if (useAtlas || useVolume) {
                    shader->setInt("sceneGradeLut", 2);
                    shader->setBool("gradePreservesGray", grade.preservesGray);
                }
                context->bindTexture2D(0, input);
                setParameters(*shader, *input, passInputs);
                context->draw(*quad_, 0, 6);
            });
            if (useExposure) context->restorePassTexture2D(1);
            if (useAtlas) context->restorePassTexture2D(2);
            if (useVolume) context->restorePassTexture3D(2);
            const bool ended = runRenderCommand(name, [&] { context->endRendering(); });
            if (!context->checkErrors(name) || !drawn || !ended) return RenderGraphPassResult::Failed;
            if (useExposure) sampledExposureState_ = true;
            if (useAtlas) appliedSceneGrade_ = SceneGradeStatus::Atlas;
            if (useVolume) appliedSceneGrade_ = SceneGradeStatus::Volume;
            return RenderGraphPassResult::Success;
        });
    return output.colors.front();
}

RenderGraphResourceHandle DisplayRenderer::addTemporalDebug(RenderGraph& graph, TemporalDebugView mode, const TemporalDebugInputs& inputs,
    glm::ivec2 displayExtent, glm::vec2 jitterUV, float exposure, bool hasPrevious) {
    if (!quad_ || !inputs.scene.isValid()) return {};
    std::array<RenderGraphResourceHandle, 4> sources{};
    switch (mode) {
    case TemporalDebugView::Jitter: sources[0] = inputs.scene; break;
    case TemporalDebugView::Velocity: sources[0] = inputs.motion; break;
    case TemporalDebugView::Reprojection: sources[0] = inputs.reprojected; break;
    case TemporalDebugView::Rejection: sources = {inputs.current, inputs.motion, inputs.reprojected, inputs.validated}; break;
    case TemporalDebugView::ClipDifference: sources = {inputs.validated, inputs.clipped}; break;
    case TemporalDebugView::Weight: sources[0] = inputs.feedback; break;
    default: return {};
    }
    std::vector<RenderGraphResourceAccess> extra;
    for (const auto source : sources) {
        if (source.isValid() && source != inputs.scene) extra.push_back(RenderGraphResourceAccess::sampleIfWritten(source));
    }
    return addPass(graph, {inputs.scene}, displayExtent.x, displayExtent.y, "display/temporal-debug", ShaderHandle(ShaderLibrary::TemporalDebugShaderName()),
        [this, sources, mode, hasPrevious, exposure, jitterUV]
        (Shader& shader, const Texture2D& fallback, const RenderGraphPassInputs& prepared) {
            const char* names[] = {"firstInput", "secondInput", "thirdInput", "fourthInput"};
            int available = 0;
            for (int i = 0; i < 4; ++i) {
                const auto* texture = prepared.sampledTexture(sources[i]);
                if (texture) available |= 1 << i;
                shader.setInt(names[i], i);
                context_.bindTexture2D(i, texture ? texture : &fallback);
            }
            shader.setInt("mode", static_cast<int>(mode));
            shader.setInt("available", available);
            shader.setInt("hasPrevious", hasPrevious ? 1 : 0);
            shader.setVec2("jitterUV", jitterUV.x, jitterUV.y);
            shader.setFloat("exposure", exposure);
        }, std::move(extra));
}

} // 命名空间 realtimerenderingengine 结束
