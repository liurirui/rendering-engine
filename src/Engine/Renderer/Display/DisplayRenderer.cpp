#include "DisplayRenderer.h"
#include <Assets/AssetManager.h>
#include <Assets/ShaderLibrary.h>
#include <Renderer/FullscreenQuad.h>
#include <Renderer/RenderCommand.h>
#include <Renderer/RenderFrameOptions.h>
#include <RHI/Shader.h>
#include <RHI/ShaderLayout.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <set>

namespace realtimerenderingengine {
namespace {
constexpr std::array<std::string_view, 5> managedEffectNames{
    "screenTexture", "effectSceneDepth", "effectExposureState", "effectSourceExtent", "effectDestinationExtent"
};

bool completeEffectProgram(const DisplayEffect& effect, const Shader& shader) {
    const auto* layout = shader.programLayout();
    if (!layout || !layout->fragmentStorageBuffers.empty()) return false;
    // 共享同一程序的每次绘制都须覆盖完整常量集，避免沿用前一个 Pass 的程序状态。
    const auto hasValue = [&](const auto& uniform) {
        const auto& type = uniform.type;
        if (uniform.arrayCount != 1 || type.scalar != ShaderScalarType::Float || type.columns != 1) return false;
        if (uniform.name == "effectSourceExtent" || uniform.name == "effectDestinationExtent")
            return type.components == 2;
        const auto value = std::find_if(effect.parameters.begin(), effect.parameters.end(), [&](const auto& parameter) {
            return parameter.name == uniform.name;
        });
        return value != effect.parameters.end() && (std::holds_alternative<float>(value->value)
            ? type.components == 1 : type.components == 3);
    };
    if (!std::all_of(layout->standaloneUniforms.begin(), layout->standaloneUniforms.end(), hasValue)) return false;
    for (const auto& block : layout->blocks) {
        if (!block.namedParameters || !std::all_of(block.members.begin(), block.members.end(), hasValue)) return false;
        // OpenGL 会优先更新同名的独立 uniform，无法同时写入被它遮住的块成员。
        if (std::any_of(block.members.begin(), block.members.end(), [&](const auto& member) {
            return std::any_of(layout->standaloneUniforms.begin(), layout->standaloneUniforms.end(),
                [&](const auto& uniform) { return uniform.name == member.name; });
        })) return false;
    }
    for (const auto& sampler : layout->samplers) {
        if (sampler.kind != TextureKind::TwoD || sampler.bindings.size() != 1) return false;
        if (sampler.name == "screenTexture") continue;
        const auto& inputs = effect.requiredResources;
        if (sampler.name == "effectSceneDepth" &&
            std::find(inputs.begin(), inputs.end(), DisplayEffectResource::SceneDepth) != inputs.end()) continue;
        if (sampler.name == "effectExposureState" &&
            std::find(inputs.begin(), inputs.end(), DisplayEffectResource::ExposureState) != inputs.end()) continue;
        return false;
    }
    return true;
}
}

DisplayRenderer::DisplayRenderer(RenderContext& context, AssetManager& assets)
    : context_(context), assets_(assets), shaders_(assets.getShaderLibrary()), sceneGrade_(context, shaders_) {}

DisplayRenderer::~DisplayRenderer() = default;

bool DisplayRenderer::registerEffect(DisplayEffect effect) {
    if (effect.id.empty() || !effect.technique.isValid() ||
        (effect.stage != DisplayEffectStage::HdrLens && effect.stage != DisplayEffectStage::LinearDisplay) ||
        std::any_of(registeredEffects_.begin(), registeredEffects_.end(),
            [&](const DisplayEffect& entry) { return entry.id == effect.id; })) return false;
    auto& inputs = effect.requiredResources;
    std::sort(inputs.begin(), inputs.end());
    if (std::adjacent_find(inputs.begin(), inputs.end()) != inputs.end() ||
        std::any_of(inputs.begin(), inputs.end(), [](DisplayEffectResource resource) {
            return resource != DisplayEffectResource::SceneDepth && resource != DisplayEffectResource::ExposureState;
        })) return false;
    std::set<std::string_view> names;
    for (const auto& parameter : effect.parameters) {
        if (parameter.name.empty() || !names.insert(parameter.name).second ||
            std::find(managedEffectNames.begin(), managedEffectNames.end(), parameter.name) != managedEffectNames.end()) return false;
    }
    const auto shader = shaders_.getPassStrict(effect.technique, ShaderPassType::Forward);
    if (!shader || !completeEffectProgram(effect, *shader)) return false;
    // 插到同优先级的最后一个效果之后。开关变更不改登记顺序。
    const auto position = std::upper_bound(registeredEffects_.begin(), registeredEffects_.end(), effect.priority,
        [](int priority, const DisplayEffect& entry) { return priority < entry.priority; });
    registeredEffects_.insert(position, std::move(effect));
    return true;
}

bool DisplayRenderer::enableEffect(std::string_view id, bool enabled) {
    const auto found = std::find_if(registeredEffects_.begin(), registeredEffects_.end(),
        [id](const DisplayEffect& entry) { return entry.id == id; });
    if (found == registeredEffects_.end()) return false;
    found->enabled = enabled;
    return true;
}

bool DisplayRenderer::unregisterEffect(std::string_view id) {
    const auto found = std::find_if(registeredEffects_.begin(), registeredEffects_.end(),
        [id](const DisplayEffect& entry) { return entry.id == id; });
    if (found == registeredEffects_.end()) return false;
    registeredEffects_.erase(found);
    return true;
}

void DisplayRenderer::addRegisteredEffects(RenderGraph& graph, FrameColorCandidates& color, glm::ivec2 extent,
    DisplayEffectStage stage, RenderGraphResourceHandle sceneDepth, RenderGraphResourceHandle exposureState) {
    if (color.empty() || !color.front().isValid()) return;
    struct Binding {
        RenderGraphResourceHandle handle;
        const char* uniform;
        int textureUnit;
    };
    for (const auto& effect : registeredEffects_) {
        if (!effect.enabled || effect.stage != stage) continue;
        std::vector<Binding> bindings;
        for (const auto input : effect.requiredResources) {
            if (input == DisplayEffectResource::SceneDepth) bindings.push_back({sceneDepth, "effectSceneDepth", 1});
            else bindings.push_back({exposureState, "effectExposureState", 2});
        }
        if (std::any_of(bindings.begin(), bindings.end(), [](const Binding& binding) { return !binding.handle.isValid(); }))
            continue;
        if (!quad_) quad_ = createFullscreenQuad(context_);
        if (!quad_) return;

        std::vector<RenderGraphResourceAccess> reads;
        std::vector<RenderGraphResourceHandle> required;
        for (const auto& binding : bindings) {
            // 图允许读不到本帧资源，以便调用方在生成失败时仍使用前一级颜色。
            reads.push_back(RenderGraphResourceAccess::sampleIfWritten(binding.handle));
            required.push_back(binding.handle);
        }
        const auto output = addPass(graph, color, extent.x, extent.y, "display/effect/" + effect.id, effect.technique,
            [this, extent, bindings = std::move(bindings), parameters = effect.parameters]
            (Shader& shader, const Texture2D& source, const RenderGraphPassInputs& inputs) {
                shader.setVec2("effectSourceExtent", static_cast<float>(source.width()), static_cast<float>(source.height()));
                shader.setVec2("effectDestinationExtent", glm::vec2(extent));
                for (const auto& binding : bindings) {
                    shader.setInt(binding.uniform, binding.textureUnit);
                    context_.bindTexture2D(binding.textureUnit, inputs.sampledTexture(binding.handle));
                }
                for (const auto& parameter : parameters) {
                    const auto* name = parameter.name.c_str();
                    if (const auto* value = std::get_if<float>(&parameter.value)) shader.setFloat(name, *value);
                    else shader.setVec3(name, std::get<glm::vec3>(parameter.value));
                }
            }, std::move(reads), TextureFormat::RGBA16_Float, {}, {}, required, &effect);
        if (output.isValid()) color.push_back(output);
    }
}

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
    int width, int height, std::string name, const ShaderHandle& technique,
    const std::function<void(Shader&, const Texture2D&, const RenderGraphPassInputs&)>& setParameters,
    std::vector<RenderGraphResourceAccess> resources, TextureFormat colorFormat, RenderGraphResourceHandle exposureState,
    const SceneGradeInputs& grade, const std::vector<RenderGraphResourceHandle>& requiredSamples, const DisplayEffect* registered) {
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
    // 热替换可能引入新常量。只有与当前程序完整匹配的登记才进入帧图。
    if (!plain.fixed || (registered && !completeEffectProgram(*registered, *plain.fixed))) return {};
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
    const auto output = graph.createTransientFramebuffer(name.c_str(), desc);
    for (const auto candidate : inputs) resources.push_back(RenderGraphResourceAccess::sampleIfWritten(candidate));
    resources.emplace_back(output.colors.front(), TextureAccess::ColorAttachment);

    graph.addPass(name.c_str(), std::move(resources),
        [this, &graph, inputs, framebuffer = output.framebuffer, plain, atlas, volume, exposureState, grade, name, setParameters, requiredSamples]
        (RenderContext* context, const RenderGraphPassInputs& passInputs) {
            if (std::any_of(requiredSamples.begin(), requiredSamples.end(),
                [&](auto resource) { return passInputs.sampledTexture(resource) == nullptr; })) return RenderGraphPassResult::Skipped;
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
            const bool drawn = runRenderCommand(name.c_str(), [&] {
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
            const bool ended = runRenderCommand(name.c_str(), [&] { context->endRendering(); });
            if (!context->checkErrors(name.c_str()) || !drawn || !ended) return RenderGraphPassResult::Failed;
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
