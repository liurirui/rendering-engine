#include "MeshRenderer.h"
#include "SceneSampling.h"
#include "MeshPassPipeline.h"
#include "DeformationDraw.h"
#include "RigidInstancing.h"
#include "Shadow/DirectionalShadow.h"
#include <RHI/Shader.h>
#include <RHI/ShaderLayout.h>
#include "Base/Camera.h"
#include "Base/Light.h"
#include "RenderGraph/RenderGraph.h"
#include "Assets/Material.h"
#include "Assets/AssetManager.h"
#include "Base/Logger.h"
#include "Renderer/MaterialSystem.h"
#include "Assets/MeshResource.h"
#include "Renderer/IBLSystem.h"
#include "Renderer/FullscreenQuad.h"
#include "Renderer/Lighting/ClusteredLights.h"
#include "Renderer/Lighting/LocalLights.h"
#include "Renderer/RenderTarget.h"
#include "Renderer/RenderCommand.h"
#include "Renderer/RenderQueueBuilder.h"
#include "Renderer/Surface/ScreenSpaceAo.h"
#include "Renderer/Surface/ScreenSpaceReflection.h"
#include "Renderer/Surface/SceneTransmission.h"
#include "Renderer/Surface/WeightedTransparency.h"
#include "Renderer/Surface/ToonOutline.h"
#include "Renderer/Volume/AnalyticFog.h"
#include "Renderer/Volume/FroxelFog.h"
#include "Renderer/Volume/TransparentFog.h"
#include "RenderFrameInput.h"
#include "RenderFrameOptions.h"
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <tuple>
#include <stdexcept>

NAMESPACE_START

static bool requiresExactShader(const RenderItem& item) {
    return item.deformation || item.material->shadingModel == ShadingModel::Toon;
}

static Shader* resolveMaterialShader(AssetManager& assetManager, const RenderItem& item, const std::shared_ptr<Shader>& fallbackShader) {
    if (requiresExactShader(item)) {
        const auto program = assetManager.getShaderLibrary().getPassStrict(item.shader(), ShaderPassType::Forward);
        if (!program) throw std::runtime_error("Cannot load required forward material shader.");
        return program.get();
    }
    // 材质只保存 ShaderHandle。绘制时从 ShaderLibrary 查找着色器程序，找不到时使用默认光照着色器。
    if (std::shared_ptr<Shader> shader = assetManager.getShaderLibrary().get(item.shader()))
        return shader.get();
    return fallbackShader.get();
}

constexpr char screenSpaceInputUniform[] = "engineScreenSpaceInput";
constexpr char screenSpaceAoUniform[] = "engineScreenSpaceAo";
constexpr int screenSpaceInputSlot = 0;

static const char* screenSpaceInput(const ShaderProgramLayout* layout) {
    if (!layout) return nullptr;
    for (const auto& sampler : layout->samplers) {
        if (sampler.name == screenSpaceInputUniform) return screenSpaceInputUniform;
        if (sampler.name == screenSpaceAoUniform) return screenSpaceAoUniform;
    }
    return nullptr;
}

// 不透明队列按完整变体排序。同一变体的接口只需在本次建图时检查一次，下一帧重新读取热重载结果。
static bool supportsScreenSpaceAo(ShaderLibrary& shaders, const RenderQueue& queue) {
    const RenderItem* receiver = nullptr;
    for (const auto index : queue.opaqueOrder) {
        const auto& item = queue.items[index];
        if (item.shader().name != ShaderLibrary::DefaultLitShaderName()) return false;
        if (receiver && receiver->sameShader(item)) continue;
        // 天空不接收间接漫反射遮蔽，编译器可以移除它的 AO 采样器。
        if (!MaterialSystem::usesSurfaceLighting(item.shader())) continue;
        const auto shader = shaders.getPassStrict(item.shader(), ShaderPassType::Forward);
        if (!shader || !screenSpaceInput(shader->programLayout())) return false;
        receiver = &item;
    }
    return receiver != nullptr;
}

class ScopedTransmissionTexture {
public:
    ScopedTransmissionTexture(RenderContext& context, const Texture2D* input)
        : context_(context), bound_(input && context.bindPassTexture2D(screenSpaceInputSlot, *input)) {}
    ~ScopedTransmissionTexture() {
        if (bound_) context_.restorePassTexture2D(screenSpaceInputSlot);
    }
    bool bound() const { return bound_; }
private:
    RenderContext& context_;
    bool bound_;
};

using ClusteredMaterialShaders = std::map<std::vector<std::string>, std::shared_ptr<Shader>>;

struct WeightedMaterialPlan {
    RenderOrder weightedOrder;
    RenderOrder sortedOrder;
    ClusteredMaterialShaders fixed;
    ClusteredMaterialShaders clustered;
    LocalLightStats recordedLights;
    std::uint32_t fogDraws = 0;
};

static std::shared_ptr<WeightedMaterialPlan> prepareWeightedMaterialPlan(RenderContext& context, ShaderLibrary& shaders,
    const RenderQueue& queue, const ClusteredMaterialShaders& regularClusters, const ClusterLightGrid* grid) {
    const auto wantsWeighted = [&queue](std::size_t index) {
        const auto& item = queue.items[index];
        return item.material && item.material->usesWeightedTransparency() && item.shader().name == ShaderLibrary::DefaultLitShaderName();
    };
    if (std::none_of(queue.transparentOrder.begin(), queue.transparentOrder.end(), wantsWeighted) ||
        !context.supportsColorAttachmentBlend(TextureFormat::RGBA32_Float)) return {};

    auto plan = std::make_shared<WeightedMaterialPlan>();
    for (const auto index : queue.transparentOrder) {
        if (!wantsWeighted(index)) {
            plan->sortedOrder.push_back(index);
            continue;
        }
        const auto& item = queue.items[index];
        const auto& defines = item.shader().defines;
        const auto [fixed, newFixed] = plan->fixed.try_emplace(defines);
        if (newFixed) fixed->second = shaders.getWeightedTransparencyVariant(item.shader(), false);
        bool compatible = fixed->second != nullptr;
        const auto regular = regularClusters.find(defines);
        if (compatible && grid && regular != regularClusters.end() && regular->second) {
            const auto [clustered, newClustered] = plan->clustered.try_emplace(defines);
            if (newClustered) clustered->second = shaders.getWeightedTransparencyVariant(item.shader(), true, grid->addressContract);
            compatible = clustered->second != nullptr;
        }
        auto& order = compatible ? plan->weightedOrder : plan->sortedOrder;
        order.push_back(index);
    }
    return plan->weightedOrder.empty() ? nullptr : plan;
}

static bool supportsClusteredLighting(RenderContext& context) {
    if (context.backend() == RenderBackend::OpenGL) {
        const auto device = context.deviceInfo();
        if (!device || device->apiMajor < 4 || (device->apiMajor == 4 && device->apiMinor < 3)) return false;
    }
    return context.computeCapabilities() && context.maxFragmentStorageBuffers() >= 4;
}

static ClusteredMaterialShaders prepareClusteredMaterialShaders(ShaderLibrary& shaders, const RenderQueue& queue,
    const std::string& clusterAddressContract) {
    ClusteredMaterialShaders variants;
    const auto prepare = [&](const RenderOrder& order) {
        const RenderItem* previous = nullptr;
        for (const auto index : order) {
            const auto& item = queue.items[index];
            if (item.shader().name != ShaderLibrary::DefaultLitShaderName()) continue;
            if (previous && previous->sameShader(item)) continue;
            previous = &item;
            // 天空使用环境与方向光。编译器会移除所有局部灯表，不能按分簇光照的缓冲接口反射。
            if (!MaterialSystem::usesSurfaceLighting(item.shader())) continue;
            const auto [position, inserted] = variants.try_emplace(item.shader().defines);
            if (inserted) position->second = shaders.getClusteredLightingVariant(item.shader(), clusterAddressContract);
        }
    };
    prepare(queue.opaqueOrder);
    prepare(queue.transparentOrder);
    return variants;
}

static bool bindClusteredLights(RenderContext& context, const ClusterLightGrid& grid, const RenderGraphPassInputs& inputs,
    const ClusteredMaterialShaders& shaders) {
    const std::vector<StorageBufferBinding> bindings{grid.parameters.binding(0, inputs), grid.lights.binding(1, inputs),
        grid.spans.binding(2, inputs), grid.indices.binding(3, inputs)};
    if (std::any_of(bindings.begin(), bindings.end(), [](const auto& binding) { return !binding.buffer; })) return false;
    for (const auto& entry : shaders) {
        if (!entry.second) continue;
        const auto& blocks = entry.second->programLayout()->fragmentStorageBuffers;
        for (const auto& block : blocks) {
            if (block.minimumByteSize > bindings[block.binding].range.byteSize) return false;
        }
    }
    return context.bindFragmentStorageBuffers(bindings);
}

static void setupLitShaderCommon(RenderContext& context, Shader& shader, const CameraView& view,
    const DirectionLight* mainLight, const glm::mat4& lightSpaceMatrix, const IBLSystem* iblSystem) {
    // 相机、主方向光和基于图像的光照（IBL）由本渲染阶段内的绘制共享。
    shader.setMat4("projection", view.projection);
    shader.setMat4("view", view.view);
    shader.setMat4("lightSpaceMatrix", lightSpaceMatrix);
    shader.setVec3("viewPos", view.position);
    shader.setVec3("light.direction", mainLight ? mainLight->getDirection() : glm::vec3(0.0f, -1.0f, 0.0f));
    shader.setVec3("light.color", mainLight ? mainLight->getColor() : glm::vec3(0.0f));
    shader.setFloat("light.intensity", mainLight ? mainLight->getIntensity() : 0.0f);

    shader.setInt("shadowMap", 1);
    IBLSystem::bindToShader(context, shader, iblSystem);
}

struct ForwardDrawEffects {
    const Texture2D* transmission = nullptr;
    const TransparentFogBindings* fog = nullptr;
    const std::string* clusterAddress = nullptr;
    std::uint32_t* fogDraws = nullptr;
    bool captureToonOutline = false;
    float timeSeconds = 0.f;
    SceneStyleSettings style;
    float overcast = 0.f;
    const Precipitation* precipitation = nullptr;
    const RenderGraphPassInputs* inputs = nullptr;
};

// 只在前向回调内借用当前视图和已经解析的阴影资源，不跨帧保存。
struct ForwardLighting {
    CameraView view;
    const DirectionLight* mainLight;
    const glm::mat4& lightSpaceMatrix;
    const IBLSystem* iblSystem;
    const Texture2D* shadowDepth;
    const Texture2D* cascadeAtlas;
    const DirectionalShadowCascades* cascades;
    const LocalLights& localLights;
    const LocalShadowPlan& localShadows;
    const Texture2D* localAtlas;

    bool bindShadows(RenderContext& context, Shader& shader, bool clustered) const {
        const auto* layout = shader.programLayout();
        context.bindTexture2D(1, shadowDepth);
        const auto filtering = mainLight ? directionalShadowFiltering(mainLight->shadowSettings) : DirectionalShadowFiltering{};
        shader.setInt("directionalShadowFilterRadius", filtering.radius);
        shader.setFloat("directionalShadowConstantBias", filtering.constantBiasTexels);
        shader.setFloat("directionalShadowSlopeBias", filtering.slopeBiasTexels);
        shader.setFloat("directionalShadowDepthPerTexel", shadowDepth ?
            directionalShadowDepthPerTexel(lightSpaceMatrix, shadowDepth->width(), shadowDepth->height()) : 0.f);
        const bool supportsCascades = layout &&
            std::any_of(layout->samplers.begin(), layout->samplers.end(), [](const auto& sampler) {
                return sampler.name == "directionalCascadeAtlas";
            });
        const bool usesCascades = supportsCascades && cascadeAtlas && cascades;
        if (supportsCascades) {
            constexpr int atlasSlot = 15; // 纹理槽 2–11 供材质使用，12–14 供 IBL 使用。
            context.bindTexture2D(atlasSlot, usesCascades ? cascadeAtlas : nullptr);
            shader.setInt("directionalCascadeAtlas", atlasSlot);
        }
        if (usesCascades) {
            for (std::size_t index = 0; index < cascades->count; ++index) {
                const auto element = "[" + std::to_string(index) + "]";
                const auto& cascade = cascades->views[index];
                shader.setMat4(("directionalCascadeClip" + element).c_str(), cascade.clipFromWorld);
                shader.setFloat(("directionalCascadeEnd" + element).c_str(), cascade.endDistance);
                shader.setFloat(("directionalCascadeBlendStart" + element).c_str(), cascade.blendStartDistance);
                shader.setFloat(("directionalCascadeDepthPerTexel" + element).c_str(),
                    directionalShadowDepthPerTexel(cascade.clipFromWorld, cascadeAtlas->width() / 2, cascadeAtlas->height() / 2));
            }
        }
        shader.setInt("directionalCascadeCount", usesCascades ? static_cast<int>(cascades->count) : 0);
        shader.setBool("visualizeDirectionalCascades", usesCascades && mainLight && mainLight->shadowSettings.visualizeCascades);
        const bool supportsLocalAtlas = layout &&
            std::any_of(layout->samplers.begin(), layout->samplers.end(), [](const auto& sampler) {
                return sampler.name == "localShadowAtlas";
            });
        if (supportsLocalAtlas) {
            constexpr int localAtlasSlot = 16;
            context.bindTexture2D(localAtlasSlot, localAtlas);
            shader.setInt("localShadowAtlas", localAtlasSlot);
        }
        shader.setInt("localShadowColumns", localAtlas ? localShadows.tilesPerRow : 0);
        if (!clustered) bindFixedLocalLights(shader, localLights, localAtlas != nullptr);
        if (localAtlas) {
            for (const auto& tile : localShadows.tiles) {
                const auto element = "[" + std::to_string(tile.index) + "]";
                shader.setMat4(("localShadowClip" + element).c_str(), tile.clipFromWorld);
                shader.setFloat(("localShadowDepthScale" + element).c_str(), tile.perspectiveDepthScale);
            }
        }
        return shadowDepth || usesCascades;
    }
};

static void bindSceneStyle(Shader& shader, const SceneStyleSettings& style) {
    const bool enabled = style.mode == SceneStyle::Illustrated;
    const float strength = enabled && std::isfinite(style.strength) ? std::clamp(style.strength, 0.f, 1.f) : 0.f;
    const float softness = std::isfinite(style.softness) ? std::clamp(style.softness, 0.f, .5f) : .12f;
    shader.setVec2("engineSceneStyle", strength, softness);
    const auto tint = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.f, 1.f) : 1.f; };
    shader.setVec3("engineShadowTint", tint(style.shadowTint.r), tint(style.shadowTint.g), tint(style.shadowTint.b));
}

static std::uint32_t renderItemsWithMaterials(RenderContext* renderContext, AssetManager& assetManager,
    const ForwardLighting& lighting, const std::shared_ptr<Shader>& fallbackShader,
    RenderItemView items, float materialMipBias, bool screenSpaceAo, const ForwardDrawEffects& effects,
    const ClusteredMaterialShaders* clusteredShaders, LocalLightStats& lightStats,
    const ClusteredMaterialShaders* weightedShaders = nullptr, const RenderQueue* opaqueQueue = nullptr) {
    // RenderQueue 已按着色器、材质和网格排序。连续使用同一着色器时，可复用本阶段的公共状态。
    using Output = MeshPassPipeline::Output;
    RenderContext::MeshDrawScope draws(*renderContext);
    MeshPassPipeline pipeline(weightedShaders ? Output::Weighted :
        effects.captureToonOutline ? Output::ForwardWithOutline : Output::Forward);
    const char* screenInputUniform = nullptr;
    bool shadowReady = false;
    std::uint32_t transmissionDraws = 0;
    MaterialSystem::PassBindings materialBindings(materialMipBias);
    std::map<std::tuple<std::vector<std::string>, bool, bool>, std::shared_ptr<Shader>> foggedPrograms;
    const std::string emptyAddress;
    // 仅复用本轮普通前向程序。描边、透明雾和分簇等附加变体仍逐项按实际条件选择。
    const RenderItem* resolvedItem = nullptr;
    Shader* resolvedShader = nullptr;
    const auto& clusterAddress = effects.clusterAddress ? *effects.clusterAddress : emptyAddress;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        if (!item.meshResource || !item.material) {
            continue;
        }

        Shader* clustered = nullptr;
        if (clusteredShaders && item.shader().name == ShaderLibrary::DefaultLitShaderName()) {
            const auto found = clusteredShaders->find(item.shader().defines);
            if (found != clusteredShaders->end()) clustered = found->second.get();
        }
        Shader* shader = clustered;
        if (!shader && weightedShaders) shader = weightedShaders->at(item.shader().defines).get();
        if (!shader && !weightedShaders) {
            if (!resolvedItem || !resolvedItem->sameShader(item) ||
                requiresExactShader(*resolvedItem) != requiresExactShader(item)) {
                resolvedShader = resolveMaterialShader(assetManager, item, fallbackShader);
                resolvedItem = &item;
            }
            shader = resolvedShader;
        }
        if (!shader) continue;
        const Material& material = *item.material;
        const float outlineWidth = effects.captureToonOutline ? material.effectiveToonOutlineWidth() : 0.f;
        std::shared_ptr<Shader> outlineProgram;
        if (outlineWidth > 0.f) {
            auto handle = item.shader();
            handle.defines.emplace_back("ENGINE_TOON_OUTLINE_CAPTURE");
            auto& library = assetManager.getShaderLibrary();
            if (clustered) outlineProgram = library.getClusteredLightingVariant(handle, clusterAddress);
            if (!outlineProgram) {
                outlineProgram = library.getPassStrict(handle, ShaderPassType::Forward);
                if (outlineProgram) clustered = nullptr;
            }
            if (outlineProgram) shader = outlineProgram.get();
        }
        Shader* foggedShader = nullptr;
        if (effects.fog && effects.fog->active() && item.shader().name == ShaderLibrary::DefaultLitShaderName()) {
            const bool glass = effects.transmission && item.material->hasTransmission();
            const auto [program, inserted] = foggedPrograms.try_emplace(std::tuple(item.shader().defines, clustered != nullptr, glass));
            if (inserted) program->second = assetManager.getShaderLibrary().getFoggedForwardVariant(item.shader(),
                weightedShaders != nullptr, clustered != nullptr, clusterAddress, effects.fog->froxelComposite, glass);
            foggedShader = program->second.get();
        }
        const ScopedTransparentFogTextures fogTextures(*renderContext, foggedShader ? effects.fog : nullptr);
        if (!fogTextures.ready()) foggedShader = nullptr;
        if (foggedShader) {
            shader = foggedShader;
            if (effects.fogDraws) ++*effects.fogDraws;
        }
        if (clustered) ++lightStats.clusteredDraws;
        else ++lightStats.fixedDraws;
        if (pipeline.bind(*renderContext, *shader, item, bool(outlineProgram))) {
            setupLitShaderCommon(*renderContext, *shader, lighting.view, lighting.mainLight,
                lighting.lightSpaceMatrix, lighting.iblSystem);
            const bool defaultLit = shader == fallbackShader.get() ||
                item.shader().name == ShaderLibrary::DefaultLitShaderName();
            if (defaultLit) {
                bindSceneStyle(*shader, effects.style);
                if (effects.precipitation)
                    effects.precipitation->bind(*renderContext, *shader, *effects.inputs);
                else
                    shader->setBool("hasPrecipitationDepth", false);
            }
            MaterialSystem::bindEnvironment(*shader, item.shader(), effects.timeSeconds, effects.overcast);
            if (foggedShader) effects.fog->setParameters(*shader);
            const auto* layout = shader->programLayout();
            screenInputUniform = screenSpaceInput(layout);
            if (screenInputUniform) {
                shader->setBool("hasEngineScreenSpaceAo", screenSpaceAo);
                shader->setInt(screenInputUniform, screenSpaceAo ? screenSpaceInputSlot : 2);
                // 不透明队列从不读取透射背景，切换程序时清除上一阶段的标记即可。
                if (opaqueQueue && defaultLit && screenInputUniform == screenSpaceInputUniform)
                    shader->setBool("hasEngineTransmissionInput", false);
            }
            shadowReady = lighting.bindShadows(*renderContext, *shader, clustered != nullptr);
        }

        materialBindings.bind(*renderContext, item.material, *shader);
        if (outlineProgram) {
            shader->setVec3("toonOutlineColor", material.toonOutlineColor);
            shader->setFloat("toonOutlineWidth", outlineWidth);
        }
        shader->setBool("hasNormalMap", material.hasNormalMap() && item.supportsNormalMapping);
        shader->setMat4("model", item.worldMatrix);
        shader->setBool("receiveShadows", item.receiveShadows && shadowReady);
        shader->setBool("receiveLocalShadows", item.receiveShadows && lighting.localAtlas);
        const bool supportsTransmission = screenInputUniform == screenSpaceInputUniform &&
            item.shader().name == ShaderLibrary::DefaultLitShaderName();
        ScopedTransmissionTexture transmission(*renderContext, supportsTransmission && material.hasTransmission() ? effects.transmission : nullptr);
        if (supportsTransmission && !opaqueQueue) {
            // 透明材质按排序交替绘制。每次绘制结束即归还临时采样槽。
            shader->setBool("hasEngineTransmissionInput", transmission.bound());
            shader->setInt(screenInputUniform, screenSpaceAo || transmission.bound() ? screenSpaceInputSlot : 2);
        }
        i += drawRenderRun(*renderContext, *shader, items, i, opaqueQueue && opaqueQueue->enableInstancing,
            opaqueQueue ? &opaqueQueue->executionStats->opaqueInstancing : nullptr) - 1;
        if (transmission.bound()) ++transmissionDraws;
    }
    return transmissionDraws;
}
static std::optional<TextureFormat> sceneBlendFormat(RenderContext& context) {
    const auto usage = TextureUsage::ColorAttachment | TextureUsage::Sampled | TextureUsage::ResolveDestination;
    for (const auto format : {TextureFormat::RGBA32_Float, TextureFormat::RGBA16_Float}) {
        if (context.supportsColorAttachmentBlend(format) && context.supportsAttachmentSamples(format, usage, 1))
            return format;
    }
    // 没有声明设备类型的宿主后端继续使用原默认格式。
    if (context.backend() == RenderBackend::Unknown) return TextureFormat::RGBA32_Float;
    return std::nullopt;
}

static RenderTargetDesc sceneTargetDescription(int width, int height, TextureFormat colorFormat) {
    SamplerInfo depthSampler;
    depthSampler.minFilter = depthSampler.magFilter = TexelFilter::Nearest;
    depthSampler.addressMode = SamplerAddressMode::ClampToEdge;
    RenderTargetDesc sceneTargetDesc;
    sceneTargetDesc.debugName = "scene/hdr";
    sceneTargetDesc.width = width;
    sceneTargetDesc.height = height;
    RenderTargetColorDesc sceneColor;
    sceneColor.format = colorFormat;
    sceneColor.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    sceneColor.clearColor = glm::vec4(0.1f, 0.05f, 0.15f, 1.0f);
    sceneColor.resolveDestination = true;
    sceneTargetDesc.colors.emplace_back(sceneColor);
    // 泛光单独读取材质自发光遮罩。
    RenderTargetColorDesc bloomMask;
    bloomMask.format = colorFormat;
    bloomMask.sampler.addressMode = sceneColor.sampler.addressMode;
    bloomMask.clearColor = glm::vec4(0.0f);
    bloomMask.resolveDestination = true;
    sceneTargetDesc.colors.emplace_back(bloomMask);
    sceneTargetDesc.depth.enabled = true;
    sceneTargetDesc.depth.format = TextureFormat::D24_UNorm_S8_UInt;
    sceneTargetDesc.depth.sampler = depthSampler;
    return sceneTargetDesc;
}

MeshRenderer::MeshRenderer(RenderContext& renderContext, AssetManager& assetManager)
    : renderContext_(renderContext), assetManager_(assetManager) {
    depthMapShader = assetManager_.getShaderLibrary().getPassStrict(
        ShaderHandle(ShaderLibrary::DepthOnlyShaderName()), ShaderPassType::Shadow);
    defaultLitShader = assetManager_.getShaderLibrary().getPass(
        ShaderHandle(ShaderLibrary::DefaultLitShaderName()), ShaderPassType::Forward);
    Logger::Info("Scene HDR target configured. colorAttachment=0, bloomMaskAttachment=1");
}

RenderTarget& MeshRenderer::selectSceneTarget(std::uint32_t rawRequest, SceneSampleFallback constraint) {
    const auto requested = constraint == SceneSampleFallback::None ? rawRequest : 1u;
    // 即使沿用单采样目标，也须刷新本帧原因。例如从体积雾切到显式 1×。
    if (requested == 1) sampleFallback_ = constraint;
    const bool requestChanged = requested != requestedSamples_;
    if (!requestChanged && !resolveFailed_) return multisampleTarget_ ? *multisampleTarget_ : *sceneTarget_;

    requestedSamples_ = requested;
    lightDebugFramebuffer_ = {};
    multisampleTarget_.reset();
    resolveFailed_ = false;
    if (requested == 1) return *sceneTarget_;
    if (!requestChanged) {
        sampleFallback_ = SceneSampleFallback::PreviousResolveFailed;
        return *sceneTarget_;
    }

    auto desc = sceneTarget_->desc();
    desc.debugName = "scene/msaa";
    sampleFallback_ = SceneSampleFallback::None;
    for (std::uint32_t samples = requested; samples > 1; samples /= 2) {
        desc.samples = samples;
        if (!SupportsRenderTargetSamples(renderContext_, desc)) {
            if (samples == requested) sampleFallback_ = SceneSampleFallback::UnsupportedAttachments;
            continue;
        }
        auto candidate = std::make_unique<RenderTarget>(renderContext_, desc);
        if (candidate->isValid()) {
            multisampleTarget_ = std::move(candidate);
            break;
        }
        if (samples == requested) sampleFallback_ = SceneSampleFallback::TargetCreationFailed;
    }
    const auto actual = sceneSamples();
    if (actual != requested) {
        Logger::Warn("Scene MSAA fallback. requested=" + std::to_string(requested) + ", actual=" + std::to_string(actual) +
            ", reason=" + sceneSampleFallbackText(sampleFallback_));
    } else {
        Logger::Info("Scene MSAA configured. samples=" + std::to_string(actual));
    }
    return multisampleTarget_ ? *multisampleTarget_ : *sceneTarget_;
}

std::uint32_t MeshRenderer::sceneSamples() const {
    return multisampleTarget_ ? multisampleTarget_->desc().samples : 1;
}

std::size_t MeshRenderer::shadowAttachmentBytes() const {
    std::size_t bytes = 0;
    for (const auto* target : {shadowTarget_.get(), shadowCascadeAtlas_.get(), localShadowAtlas_.get(), precipitationTarget_.get()})
        if (target && target->isValid()) bytes += EstimateRenderTargetBytes(target->desc());
    return bytes;
}

std::size_t MeshRenderer::sceneAttachmentBytes() const {
    if (!hasValidTarget()) return 0;
    const auto resolvedBytes = EstimateRenderTargetBytes(sceneTarget_->desc());
    return resolvedBytes + (multisampleTarget_ ? EstimateRenderTargetBytes(multisampleTarget_->desc()) : 0);
}

bool MeshRenderer::resize(int width, int height) {
    if (width <= 0 || height <= 0) return false;
    if (hasValidTarget() && sceneTarget_->width() == width && sceneTarget_->height() == height) return true;
    // 替换附件之前，先释放借用这些附件的帧缓冲视图。
    lightDebugFramebuffer_ = {};
    transparentFramebuffer_ = {};
    opaqueReflectionFramebuffer_ = {};
    fogFramebuffer_ = {};
    toonOutlineFramebuffer_ = {};
    if (!sceneTarget_) {
        const auto format = sceneBlendFormat(renderContext_);
        if (!format) {
            Logger::Error("Scene requires a blendable floating-point color attachment.");
            return false;
        }
        auto desc = sceneTargetDescription(width, height, *format);
        desc.depth.resolve = renderContext_.supportsDepthResolve(desc.depth.format);
        sceneTarget_ = std::make_unique<RenderTarget>(renderContext_, desc);
        if (!sceneTarget_->isValid()) return false;
        if (*format == TextureFormat::RGBA16_Float) Logger::Info("Scene HDR and Bloom use blendable RGBA16F attachments.");
    } else if (!sceneTarget_->resize(width, height)) {
        return false;
    }
    multisampleTarget_.reset();
    requestedSamples_ = 1;
    sampleFallback_ = SceneSampleFallback::None;
    resolveFailed_ = false;
    return true;
}

MeshRenderer::ShadowInput MeshRenderer::addShadowPass(const DirectionLight* light, const std::optional<glm::mat4>& fittedMatrix,
    const std::shared_ptr<RenderQueue>& queue, RenderGraph& graph, glm::mat4& lightSpaceMatrix) {
    if (!light || !fittedMatrix) return {};
    if (!depthMapShader) {
        depthMapShader = assetManager_.getShaderLibrary().getPassStrict(
            ShaderHandle(ShaderLibrary::DepthOnlyShaderName()), ShaderPassType::Shadow);
    }
    if (!depthMapShader) return {};

    const auto& settings = light->shadowSettings;

    if (!shadowTarget_) {
        directionalShadowCache_.clear();
        RenderTargetDesc desc;
        desc.debugName = "shadow/directional";
        desc.width = settings.width;
        desc.height = settings.height;
        desc.depth.enabled = true;
        desc.depth.format = TextureFormat::D24_UNorm;
        desc.depth.useStencil = false;
        // PCF 显式按纹素比较深度，边缘按无遮挡处理。
        desc.depth.sampler.minFilter = desc.depth.sampler.magFilter = TexelFilter::Nearest;
        desc.depth.sampler.addressMode = SamplerAddressMode::ClampToBorder;
        shadowTarget_.reset(new RenderTarget(renderContext_, desc));
        if (!shadowTarget_->isValid()) return {};
    }
    else if (!shadowTarget_->resize(settings.width, settings.height)) {
        directionalShadowCache_.clear();
        return {};
    }

    lightSpaceMatrix = *fittedMatrix;

    return addShadowTiles("shadow.depth", "shadowPass", *shadowTarget_, directionalShadowCache_,
        {{0, lightSpaceMatrix}}, 1, {settings.width, settings.height}, queue, graph);
}

RenderGraphPassResult MeshRenderer::renderShadowView(RenderContext& context, FrameBufferInfo& framebuffer,
    const RenderQueue& queue, const glm::mat4& clipFromWorld, RenderItemView casters) {
    if (!context.beginRendering(framebuffer)) return RenderGraphPassResult::Skipped;
    const bool drawn = runRenderCommand("shadow draw", [&] {
        context.setDepthStencilState({true, true});
        RenderContext::MeshDrawScope draws(context);
        MeshPassPipeline pipeline(MeshPassPipeline::Output::Shadow);
        const Frustum frustum(clipFromWorld);
        MaterialSystem::PassBindings materialBindings;
        const bool standardDepth = context.backend() == RenderBackend::OpenGL &&
            assetManager_.getShaderLibrary().standardShadowRevision(*depthMapShader) != 0;
        bool opaqueDepthBound = false;
        for (std::size_t i = 0; i < casters.size(); ++i) {
            const auto& item = casters[i];
            if (!item.meshResource || !item.material || !frustum.intersects(item.worldBounds)) continue;
            auto* shader = depthMapShader.get();
            if (item.deformation) {
                if (!item.deformationShadowShader) throw std::runtime_error("Cannot load deformation depth shader.");
                shader = item.deformationShadowShader.get();
            }
            const Material& material = *item.material;
            const bool programChanged = pipeline.bind(context, *shader, item);
            if (programChanged) shader->setMat4("lightSpaceMatrix", clipFromWorld);
            // 蒙皮仅改变顶点位置。核验过的内置深度片元仅在遮罩裁剪时需要采样材质。
            const bool verified = item.deformation ?
                context.backend() == RenderBackend::OpenGL && item.deformationShadowRevision &&
                    item.deformationShadowRevision == shader->programRevision() : standardDepth;
            if (verified && material.alphaMode != MaterialAlphaMode::Mask) {
                if (programChanged || !opaqueDepthBound) {
                    shader->setInt("alphaMode", 0);
                    shader->setBool("hasDiffuseMap", false);
                    materialBindings = MaterialSystem::PassBindings{};
                    opaqueDepthBound = true;
                }
            } else {
                materialBindings.bind(context, item.material, *shader,
                    verified ? MaterialSystem::Inputs::Coverage : MaterialSystem::Inputs::Full);
                opaqueDepthBound = false;
            }
            shader->setMat4("model", item.worldMatrix);
            i += drawRenderRun(context, *shader, casters, i, queue.enableInstancing,
                &queue.executionStats->shadowInstancing, nullptr, &frustum,
                opaqueDepthBound ? RigidBatchPolicy::OpaqueShadow : RigidBatchPolicy::Material) - 1;
        }
    });
    const bool ended = runRenderCommand("shadow end", [&] { context.endRendering(); });
    return context.checkErrors("shadow pass") && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
}

MeshRenderer::ShadowInput MeshRenderer::addCascadeShadowPass(const DirectionalShadowCascades& cascades,
    int tileWidth, int tileHeight, const std::shared_ptr<RenderQueue>& queue, RenderGraph& graph) {
    if (!depthMapShader || tileWidth > (std::numeric_limits<int>::max)() / 2 ||
        tileHeight > (std::numeric_limits<int>::max)() / 2) return {};
    if (!prepareShadowAtlas(shadowCascadeAtlas_, "shadow/directional-atlas", 2 * tileWidth, 2 * tileHeight)) {
        cascadeShadowCache_.clear();
        return {};
    }
    std::vector<ShadowAtlasTile> tiles;
    for (std::size_t index = 0; index < cascades.count; ++index)
        tiles.push_back({static_cast<std::uint32_t>(index), cascades.views[index].clipFromWorld});
    return addShadowTiles("shadow.directional-atlas", "directionalCascadeShadow", *shadowCascadeAtlas_,
        cascadeShadowCache_, tiles, 2, {tileWidth, tileHeight}, queue, graph);
}

bool MeshRenderer::prepareShadowAtlas(std::unique_ptr<RenderTarget>& atlas, const char* name, int width, int height) {
    if (!atlas) {
        RenderTargetDesc desc;
        desc.debugName = name;
        desc.width = width;
        desc.height = height;
        desc.depth.enabled = true;
        desc.depth.format = TextureFormat::D24_UNorm;
        desc.depth.useStencil = false;
        desc.depth.sampler.minFilter = desc.depth.sampler.magFilter = TexelFilter::Nearest;
        desc.depth.sampler.addressMode = SamplerAddressMode::ClampToEdge;
        atlas = std::make_unique<RenderTarget>(renderContext_, desc);
        return atlas->isValid();
    }
    return atlas->resize(width, height);
}

Precipitation MeshRenderer::addPrecipitationPass(const RenderFrameOptions& options, glm::vec3 eye,
    const std::shared_ptr<RenderQueue>& queue, RenderGraph& graph) {
    if (!options.surfaceWeather.active() || renderContext_.backend() != RenderBackend::OpenGL) {
        precipitationCache_.clear();
        precipitationTarget_.reset();
        return {};
    }
    if (!depthMapShader) {
        depthMapShader = assetManager_.getShaderLibrary().getPassStrict(
            ShaderHandle(ShaderLibrary::DepthOnlyShaderName()), ShaderPassType::Shadow);
    }
    constexpr int resolution = 2048;
    if (!depthMapShader || !prepareShadowAtlas(precipitationTarget_, "weather/shelter", resolution, resolution)) {
        precipitationCache_.clear();
        return {};
    }

    // 320 米的正交区域按 40 米（256 纹素）平移。相机小幅移动与太阳转动不改变采样网格。
    const glm::vec3 center = glm::round(eye / 40.f) * 40.f;
    const auto view = glm::lookAt(center + glm::vec3(0, 256, 0), center, glm::vec3(0, 0, -1));
    Precipitation result;
    result.clipFromWorld = glm::ortho(-160.f, 160.f, -160.f, 160.f, 0.f, 512.f) * view;
    const auto tile = addShadowTiles("weather.shelter", "precipitationDepth", *precipitationTarget_,
        precipitationCache_, {{0, result.clipFromWorld}}, 1, {resolution, resolution}, queue, graph, true);
    result.depth = tile.handle;
    result.cached = !tile.tilesToRender;
    result.surface = options.surfaceWeather;
    result.time = std::isfinite(options.time) ? options.time : 0.f;
    return result;
}

MeshRenderer::ShadowInput MeshRenderer::addLocalShadowPass(const LocalShadowPlan& plan,
    const std::shared_ptr<RenderQueue>& queue, RenderGraph& graph) {
    if (plan.tiles.empty()) {
        localShadowAtlas_.reset();
        localShadowCache_.clear();
        return {};
    }
    if (!depthMapShader) {
        depthMapShader = assetManager_.getShaderLibrary().getPassStrict(
            ShaderHandle(ShaderLibrary::DepthOnlyShaderName()), ShaderPassType::Shadow);
    }
    if (!depthMapShader || !prepareShadowAtlas(localShadowAtlas_, "shadow/local-atlas", plan.stats.atlasExtent.x,
        plan.stats.atlasExtent.y)) {
        localShadowCache_.clear();
        return {};
    }
    return addShadowTiles("shadow.local-atlas", "localShadows", *localShadowAtlas_, localShadowCache_,
        plan.tiles, plan.tilesPerRow, glm::ivec2(plan.tileResolution), queue, graph);
}

MeshRenderer::ShadowInput MeshRenderer::addShadowTiles(const char* resourceName, const char* passName,
    RenderTarget& target, ShadowTileCache& cache, const std::vector<ShadowAtlasTile>& tiles,
    int columns, glm::ivec2 tileExtent, const std::shared_ptr<RenderQueue>& queue, RenderGraph& graph, bool shelter) {
    const auto casters = shelter ? queue->shelterCasters() : queue->shadowCasters();
    const auto programRevision = assetManager_.getShaderLibrary().standardShadowRevision(*depthMapShader);
    const bool preserve = cache.canPreserve(tileExtent, columns, programRevision);
    std::vector<ShadowTileContent> refreshed;
    std::vector<ShadowAtlasTile> dirtyViews;
    for (const auto& tile : tiles) {
        if (programRevision) {
            if (preserve && cache.matches(tile, casters)) continue;
            refreshed.push_back(describeShadowTile(tile, casters));
        }
        dirtyViews.push_back(tile);
    }
    // 当前计划的所有瓦片都要重画时，先整图清空一次。旧布局中本帧未使用的槽也随之失效。
    const bool reuseContents = preserve && dirtyViews.size() < tiles.size();
    if (!reuseContents) cache.clear();
    const auto atlas = graph.importTexture(resourceName, *target.depthTexture(), reuseContents);
    if (dirtyViews.empty()) return {atlas, 0};

    // 单区覆盖整张深度图。只有图集局部更新需要载入上帧其余瓦片。
    auto& framebuffer = target.framebuffer();
    auto attachment = framebuffer.depthStencilAttachment;
    const bool single = columns == 1 && tiles.size() == 1;
    if (reuseContents) attachment.action = AttachmentAction::Load;
    const auto count = static_cast<std::uint32_t>(dirtyViews.size());
    graph.addPass(passName, {RenderGraphResourceAccess::depthAttachment(atlas, attachment, DepthAttachmentUse::Write)},
        [this, queue, casters, &framebuffer, &cache, reuseContents, single, programRevision, tiles = std::move(dirtyViews),
            refreshed = std::move(refreshed), columns, tileExtent](RenderContext* context) mutable {
            // 深度附件一旦开始更新，失败时不得再把旧内容当成有效缓存。
            const auto result = single ? renderShadowView(*context, framebuffer, *queue, tiles.front().clipFromWorld, casters) :
                renderShadowAtlas(*context, framebuffer, *queue, tiles, columns, tileExtent, reuseContents);
            if (result != RenderGraphPassResult::Success) {
                cache.clear();
            } else if (programRevision) {
                cache.publish(std::move(refreshed), tileExtent, columns, programRevision, context->recordingSubmission());
            }
            return result;
        });
    return {atlas, count};
}

RenderGraphPassResult MeshRenderer::renderShadowAtlas(RenderContext& context, FrameBufferInfo& framebuffer,
    const RenderQueue& queue, const std::vector<ShadowAtlasTile>& tiles, int columns, glm::ivec2 tileExtent,
    bool preserveOtherTiles) {
    if (!preserveOtherTiles) {
        if (!context.beginRendering(framebuffer)) return RenderGraphPassResult::Skipped;
        const bool cleared = runRenderCommand("clear shadow atlas", [&] { context.endRendering(); });
        if (!context.checkErrors("clear shadow atlas") || !cleared) return RenderGraphPassResult::Failed;
    }
    struct RestoreFramebuffer {
        FrameBufferInfo& target;
        ~RestoreFramebuffer() {
            target.area = {};
            target.depthStencilAttachment.action = AttachmentAction::Clear;
        }
    } restore{framebuffer};
    framebuffer.depthStencilAttachment.action = preserveOtherTiles ? AttachmentAction::Clear : AttachmentAction::Load;
    for (const auto& tile : tiles) {
        const auto index = static_cast<int>(tile.index);
        framebuffer.area = {index % columns * tileExtent.x, index / columns * tileExtent.y, tileExtent.x, tileExtent.y};
        if (renderShadowView(context, framebuffer, queue, tile.clipFromWorld, queue.shadowCasters()) != RenderGraphPassResult::Success)
            return RenderGraphPassResult::Failed;
    }
    return RenderGraphPassResult::Success;
}

void MeshRenderer::updateEnvironment(const std::string& hdrPath) {
    if (hdrPath.empty()) {
        iblSystem_.reset();
        lastEnvironmentFailure_.clear();
        return;
    }
    if (!iblSystem_) iblSystem_ = std::make_unique<IBLSystem>(renderContext_);
    if (iblSystem_->initialize(hdrPath, assetManager_)) {
        lastEnvironmentFailure_.clear();
    } else if (lastEnvironmentFailure_ != hdrPath) {
        lastEnvironmentFailure_ = hdrPath;
        Logger::Warn("Scene environment lighting disabled. hdr=" + assetManager_.resolvePath(hdrPath));
    }
}

static RenderGraphPassResult drawOpaqueColorCopy(RenderContext& context, FrameBufferInfo& target, const Geometry& quad,
    Shader& shader, const Texture2D& source, const char* name) {
    if (!context.beginRendering(target)) return RenderGraphPassResult::Skipped;
    const bool drawn = runRenderCommand(name, [&] {
        context.setDepthStencilState({false, false});
        GraphicsPipeline pipeline;
        pipeline.shader = &shader;
        pipeline.rasterizationState.cullMode = CullMode::None;
        context.bindPipeline(pipeline);
        shader.setInt("opaqueSource", 0);
        if (!context.bindPassTexture2D(0, source)) throw std::runtime_error("Opaque color copy could not bind its source.");
        context.draw(quad, 0, 6);
    });
    const bool ended = runRenderCommand(name, [&] { context.endRendering(); });
    if (!context.checkErrors(name) || !ended) return RenderGraphPassResult::Failed;
    if (drawn) return RenderGraphPassResult::Success;
    // 载入原附件且尚未提交绘制时，主场景颜色仍完整。
    if (target.colorAttachments.front().action == AttachmentAction::Load) return RenderGraphPassResult::Skipped;
    return RenderGraphPassResult::Failed;
}

RenderGraphResourceHandle MeshRenderer::addOpaqueColorSnapshot(RenderGraph& graph, RenderGraphResourceHandle source,
    RenderGraphPassHandle opaquePass, const RenderTarget& sourceTarget) {
    constexpr auto name = "scene/opaque-color";
    const auto shader = assetManager_.getShaderLibrary().getPassStrict(
        ShaderHandle(ShaderLibrary::OpaqueColorCopyShaderName()), ShaderPassType::Forward);
    if (!shader) return {};
    if (!fullscreenQuad_) fullscreenQuad_ = createFullscreenQuad(renderContext_);
    if (!fullscreenQuad_) return {};

    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = sourceTarget.width();
    desc.height = sourceTarget.height();
    RenderTargetColorDesc color;
    color.format = sourceTarget.desc().colors.front().format;
    color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    desc.colors.push_back(color);
    const auto snapshot = graph.createTransientFramebuffer(name, desc);
    const auto destination = snapshot.colors.front();

    // 锁定不透明阶段写入的版本。后续透明和调试阶段只能在快照读取后覆盖主颜色。
    auto input = RenderGraphResourceAccess::sampleIfWritten(source);
    input.producer = opaquePass;
    graph.addPass(name, {input, {destination, TextureAccess::ColorAttachment}},
        [this, &graph, source, framebuffer = snapshot.framebuffer, shader, name](RenderContext* context,
            const RenderGraphPassInputs& inputs) {
            const auto* sceneColor = inputs.sampledTexture(source);
            auto* target = graph.framebufferTarget(framebuffer);
            if (!sceneColor || !target) return RenderGraphPassResult::Skipped;
            return drawOpaqueColorCopy(*context, target->framebuffer(), *fullscreenQuad_, *shader, *sceneColor, name);
        });
    return destination;
}

bool MeshRenderer::addOpaqueReflectionCopy(RenderGraph& graph, RenderGraphResourceHandle source,
    RenderGraphResourceHandle destination, const ColorAttachment& sceneColor) {
    const auto shader = assetManager_.getShaderLibrary().getPassStrict(
        ShaderHandle(ShaderLibrary::OpaqueColorCopyShaderName()), ShaderPassType::Forward);
    if (!shader) return false;
    if (!fullscreenQuad_) fullscreenQuad_ = createFullscreenQuad(renderContext_);
    if (!fullscreenQuad_) return false;
    if (opaqueReflectionFramebuffer_.colorAttachments.empty()) {
        auto attachment = sceneColor;
        attachment.action = AttachmentAction::Load;
        opaqueReflectionFramebuffer_.colorAttachments.push_back(attachment);
    }
    constexpr auto name = "scene/ssr-apply";
    graph.addPass(name, {RenderGraphResourceAccess::sampleIfWritten(source),
        RenderGraphResourceAccess::colorAttachment(destination, opaqueReflectionFramebuffer_.colorAttachments.front())},
        [this, source, shader, name](RenderContext* context, const RenderGraphPassInputs& inputs) {
            const auto* reflected = inputs.sampledTexture(source);
            if (!reflected) return RenderGraphPassResult::Skipped;
            const auto result = drawOpaqueColorCopy(*context, opaqueReflectionFramebuffer_, *fullscreenQuad_, *shader, *reflected, name);
            screenSpaceReflectionApplied_ = result == RenderGraphPassResult::Success;
            return result;
        });
    return true;
}

void MeshRenderer::addReflectionPasses(RenderGraph& graph, ScenePassOutput& output, const CameraView& view,
    const std::shared_ptr<const RenderQueue>& queue, const ScreenSpaceReflectionOptions& options,
    float materialMipBias, bool composite, SceneReflectionTerms terms) {
    if (!screenSpaceReflection_) screenSpaceReflection_ = std::make_unique<ScreenSpaceReflection>();
    auto& shaders = assetManager_.getShaderLibrary();
    // 未导出时直接读不透明阶段的主颜色。金字塔与合成均写独立目标，写回排在两次读取之后。
    const auto source = output.opaqueColor.isValid() ? output.opaqueColor : output.hdr;
    output.reflectionTrace = screenSpaceReflection_->addTrace(graph, renderContext_, shaders, source,
        output.depthHierarchy, output.normalRoughness, view, options);
    if (!output.reflectionTrace.isValid()) return;
    if (options.measureTrace) {
        output.reflectionMeasurement = screenSpaceReflection_->addMeasurement(graph, renderContext_, shaders,
            output.reflectionTrace, output.depthHierarchy, output.normalRoughness, view, options);
    }
    if (!composite) return;

    if (!terms.response.isValid()) {
        terms = addSceneReflectionTermsPass(graph, shaders, queue, targetExtent(), view, materialMipBias,
            iblSystem_.get(), output.precipitation, false);
    }
    terms.normalRoughness = output.normalRoughness;
    const auto candidate = screenSpaceReflection_->addComposite(graph, shaders, source, output.reflectionTrace, terms,
        output.depthHierarchy, view, options);
    // 合成失败时透明仍载入原颜色，未成功回写的候选不能作为不透明结果发布。
    if (candidate.isValid() && addOpaqueReflectionCopy(graph, candidate, output.hdr,
        sceneTarget_->framebuffer().colorAttachments.front())) {
        output.reflectedOpaqueColor = candidate;
    }
}

// 图中一次发布整组解析结果。传入深度时，后续通道需要同步切换深度、颜色与遮罩的版本。
static RenderGraphPassHandle addSceneResolve(RenderGraph& graph, RenderTarget& source, RenderTarget& destination,
    RenderGraphPassHandle maskWriter, RenderGraphResourceHandle& hdr, RenderGraphResourceHandle& bloom,
    RenderGraphResourceHandle* depth) {
    const auto resolvedHdr = graph.importTexture("scene.hdr", *destination.colorTexture());
    const auto resolvedBloom = graph.importTexture("scene.bloomMask", *destination.colorTexture(1));
    RenderGraphResourceAccess maskSource(bloom, TextureAccess::ResolveSource);
    maskSource.producer = maskWriter;
    std::vector<RenderGraphResourceAccess> resources{
        {hdr, TextureAccess::ResolveSource}, maskSource,
        {resolvedHdr, TextureAccess::ResolveDestination}, {resolvedBloom, TextureAccess::ResolveDestination}};
    hdr = resolvedHdr;
    bloom = resolvedBloom;
    if (depth) {
        resources.emplace_back(*depth, TextureAccess::ResolveSource);
        *depth = graph.importTexture("scene.depth", *destination.depthTexture());
        resources.emplace_back(*depth, TextureAccess::ResolveDestination);
    }
    return graph.addPass("sceneResolve", std::move(resources),
        [&source, &destination, includeDepth = depth != nullptr](RenderContext* context) {
            const bool success = includeDepth
                ? context->resolveColorsAndDepth(source.framebuffer(), destination.framebuffer())
                : context->resolveColors(source.framebuffer(), destination.framebuffer());
            return success ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
}

void MeshRenderer::resetFrameStats(const RenderFrameOptions& options) {
    localShadowStats_ = {};
    localLightStats_ = {};
    ambientOcclusionApplied_ = false;
    screenSpaceReflectionApplied_ = false;
    sceneFogStatus_ = SceneFogStatus::Disabled;
    froxelFogStats_ = {};
    if (options.froxelFog.enabled && options.froxelFog.temporal.requested())
        froxelFogStats_.temporal = FroxelTemporalStatus::Unavailable;
    if (options.froxelFog.enabled && options.froxelFog.directionalLighting.enabled)
        froxelFogStats_.directionalLighting = FroxelDirectionalLightingStatus::Unavailable;
    if (options.froxelFog.enabled && options.froxelFog.localLighting.enabled && options.froxelFog.localLighting.maxLightsPerVoxel)
        froxelFogStats_.localLighting = FroxelLocalLightingStatus::Unavailable;
    transparentTransmissionDraws_ = 0;
    weightedTransparencyDraws_ = 0;
    transparentFogDraws_ = 0;
    localLightStats_.requested = options.localLighting.mode;
}

std::shared_ptr<RenderQueue> MeshRenderer::buildRenderQueue(const RenderFrameInput& input, const CameraView& view,
    const RenderFrameOptions& options, bool shadowCasters) {
    auto renderQueue = std::make_shared<RenderQueue>();
    // 只借用上一视图的数量估算容量。资源、可见性和顺序均由本次输入决定。
    const auto count = input.instances.size();
    renderQueue->opaqueOrder.reserve((std::min<std::size_t>)(lastRenderStats_->opaqueItems, count));
    renderQueue->shadowOrder.reserve((std::min<std::size_t>)(lastRenderStats_->shadowItems, count));
    renderQueue->transparentOrder.reserve((std::min<std::size_t>)(lastRenderStats_->transparentItems, count));
    const bool shelter = options.surfaceWeather.active() && renderContext_.backend() == RenderBackend::OpenGL;
    const auto casters = shelter ? CasterMode::Shelter : shadowCasters ? CasterMode::Shadows : CasterMode::None;
    RenderQueueBuilder().build(input, view, *renderQueue, &renderContext_, casters);
    auto& shaders = assetManager_.getShaderLibrary();
    // 同一帧的形变深度程序只区分关节容量和表情输入。失败不复用，下一项仍可重新解析。
    const RenderItem* lastDeformedCaster = nullptr;
    for (const auto index : renderQueue->shadowOrder) {
        auto& caster = renderQueue->items[index];
        if (!caster.deformation) continue;
        if (lastDeformedCaster && lastDeformedCaster->deformation->jointCapacity == caster.deformation->jointCapacity &&
            lastDeformedCaster->deformation->morph == caster.deformation->morph) {
            caster.deformationShadowShader = lastDeformedCaster->deformationShadowShader;
            caster.deformationShadowRevision = lastDeformedCaster->deformationShadowRevision;
            continue;
        }
        // 纯表情网格连续两帧处于中性时复用原顶点，此时没有形变宏或形变属性。
        const bool deformed = caster.deformation->jointCapacity || caster.deformation->morph;
        ShaderHandle handle(deformed ? ShaderLibrary::DeformedDepthShaderName() : ShaderLibrary::DepthOnlyShaderName());
        useDeformationDefines(handle, *caster.deformation);
        caster.deformationShadowShader = shaders.getPassStrict(handle, ShaderPassType::Shadow);
        if (caster.deformationShadowShader) {
            caster.deformationShadowRevision = shaders.standardShadowRevision(*caster.deformationShadowShader, handle);
            lastDeformedCaster = &caster;
        }
    }
    // 相机移动会连续改变可见数量。分析器保留逐帧统计，日志只汇总最近的变化，避免在绘制前反复同步写盘。
    queueReportPending_ = queueReportPending_ ||
        lastRenderStats_->submittedItems != renderQueue->stats.submittedItems ||
        lastRenderStats_->visibleItems != renderQueue->stats.visibleItems ||
        lastRenderStats_->culledItems != renderQueue->stats.culledItems ||
        lastRenderStats_->transparentItems != renderQueue->stats.transparentItems;
    const auto now = std::chrono::steady_clock::now();
    if (queueReportPending_ && now >= nextQueueReport_) {
        Logger::Info("Render queue stats. submitted=" + std::to_string(renderQueue->stats.submittedItems) +
            ", visible=" + std::to_string(renderQueue->stats.visibleItems) +
            ", culled=" + std::to_string(renderQueue->stats.culledItems) +
            ", shadow=" + std::to_string(renderQueue->stats.shadowItems) +
            ", opaque=" + std::to_string(renderQueue->stats.opaqueItems) +
            ", transparent=" + std::to_string(renderQueue->stats.transparentItems) +
            ", triangles=" + std::to_string(renderQueue->stats.visibleTriangles));
        queueReportPending_ = false;
        nextQueueReport_ = now + std::chrono::seconds(1);
    }
    if (lastRenderStats_->missingUVs != renderQueue->stats.missingUVs) {
        for (const auto& issue : renderQueue->stats.missingUVs) {
            const auto& previous = lastRenderStats_->missingUVs;
            if (std::find(previous.begin(), previous.end(), issue) == previous.end())
                Logger::Warn("Missing material UV. " + issue);
        }
    }
    renderQueue->enableInstancing = options.enableInstancing && renderContext_.backend() == RenderBackend::OpenGL;
    // 保持 getRenderStats() 返回的引用地址稳定。各阶段在当前帧图执行时追加调用数。
    *lastRenderStats_ = renderQueue->stats;
    renderQueue->executionStats = lastRenderStats_;
    return renderQueue;
}
struct MeshRenderer::ScenePlan {
    bool shadowDebug = false;
    std::optional<AnalyticFog> fog;
    bool wantsFroxelFog = false;
    bool hasVolumePath = false;
    bool wantsAo = false;
    bool traceRequested = false;
    SceneSampling sampling;
    bool billboards = false;
    bool canBuildVolumeClusters = false;
};

MeshRenderer::ScenePlan MeshRenderer::planScene(const RenderFrameInput& input, const CameraView& view,
    const RenderFrameOptions& options, const DirectionLight* mainLight, const RenderQueue& renderQueue, bool hasLocalLights) {
    ScenePlan scene;
    auto& shaders = assetManager_.getShaderLibrary();
    scene.shadowDebug = mainLight && mainLight->shadowSettings.visualizeCascades;
    auto requestedFog = options.analyticFog;
    requestedFog.enabled |= options.froxelFog.enabled;
    scene.fog = resolveAnalyticFog(requestedFog, view.position.y, scene.shadowDebug, sceneFogStatus_);
    const bool localFog = options.froxelFog.enabled && sceneFogStatus_ == SceneFogStatus::Disabled &&
        std::any_of(input.fogMedia.begin(), input.fogMedia.end(), [](const RenderFogMedium& entry) {
            return std::isfinite(entry.medium.extinction) && entry.medium.extinction > 0.f;
        });
    if (localFog && scene.shadowDebug) sceneFogStatus_ = SceneFogStatus::ShadowDebug;
    scene.wantsFroxelFog = options.froxelFog.enabled && (scene.fog || (localFog && !scene.shadowDebug));
    const auto compute = scene.wantsFroxelFog ? renderContext_.computeCapabilities() : std::nullopt;
    scene.hasVolumePath = compute && renderContext_.supportsStorageImageFormat(TextureFormat::RGBA16_Float, TextureKind::ThreeD);
    const auto& aoSettings = options.screenSpaceAo;
    scene.wantsAo = aoSettings.enabled && std::isfinite(aoSettings.radius) && aoSettings.radius > 0.f &&
        std::isfinite(aoSettings.strength) && aoSettings.strength > 0.f && supportsScreenSpaceAo(shaders, renderQueue);
    scene.traceRequested = options.screenSpaceReflection.requestsTrace() && SceneTextureHierarchy::supported(renderContext_);
    scene.billboards = input.billboards && !input.billboards->empty() && !scene.shadowDebug &&
        renderContext_.supportsInstanceStream();
    SceneDepthNeeds needs;
    needs.fog = scene.fog || scene.hasVolumePath;
    needs.ambientOcclusion = scene.wantsAo;
    needs.reflections = scene.traceRequested && options.screenSpaceReflection.enabled && !scene.shadowDebug;
    needs.billboards = scene.billboards;
    scene.sampling = planSceneSampling(options, needs, sceneTarget_->desc().depth.resolve);
    scene.canBuildVolumeClusters = scene.hasVolumePath && std::isfinite(requestedFog.maxDistance) &&
        requestedFog.maxDistance > Camera::nearPlane && options.froxelFog.localLighting.enabled &&
        options.froxelFog.localLighting.maxLightsPerVoxel > 0 && hasLocalLights &&
        compute->maxStorageBuffersPerStage >= 8 && compute->maxStorageBufferBindings >= 12;
    return scene;
}

struct MeshRenderer::LocalLightingPlan {
    ClusteredMaterialShaders clusteredShaders;
    std::shared_ptr<ClusterLightGrid> grid, volumeGrid;
    LocalShadowPlan shadows;
    ShadowInput local;
};

MeshRenderer::LocalLightingPlan MeshRenderer::scheduleLocalLighting(RenderGraph& rg, const CameraView& view,
    const RenderFrameOptions& options, const std::shared_ptr<RenderQueue>& renderQueue,
    LocalLights& localLights, bool wantsLocalAtlas, bool canBuildVolumeClusters) {
    LocalLightingPlan result;
    auto& shaders = assetManager_.getShaderLibrary();
    localLightStats_.clippedPointLights = localLights.pointCount - localLights.fixedPointCount();
    localLightStats_.clippedSpotLights = localLights.data.size() - localLights.pointCount - localLights.fixedSpotCount();
    const bool clipsFixedLights = localLightStats_.clippedPointLights || localLightStats_.clippedSpotLights;
    const bool wantsClusters = options.localLighting.mode == LocalLightingMode::Clustered ||
        (options.localLighting.mode == LocalLightingMode::Automatic && clipsFixedLights);
    std::optional<ClusterLightBuildPrograms> clusterPrograms;
    bool canBuildClusters = false;
    if (wantsClusters) {
        if (localLights.data.empty()) localLightStats_.fallback = LocalLightingFallback::EmptyLights;
        else if (!supportsClusteredLighting(renderContext_)) localLightStats_.fallback = LocalLightingFallback::Unsupported;
        else {
            clusterPrograms = shaders.getClusterLightBuildPrograms();
            result.clusteredShaders = prepareClusteredMaterialShaders(shaders, *renderQueue,
                clusterPrograms ? clusterPrograms->addressContract : std::string{});
            canBuildClusters = std::any_of(result.clusteredShaders.begin(), result.clusteredShaders.end(), [](const auto& entry) {
                return entry.second != nullptr;
            });
            if (!canBuildClusters) localLightStats_.fallback = LocalLightingFallback::ShaderUnavailable;
        }
    }
    const auto device = wantsLocalAtlas ? renderContext_.deviceInfo() : std::nullopt;
    const auto maxShadowExtent = device ? device->maxTexture2DDimension : 2048u;
    auto localShadows = planLocalShadows(localLights, options.localShadows, maxShadowExtent, canBuildClusters);
    if (!clusterPrograms && canBuildVolumeClusters) clusterPrograms = shaders.getClusterLightBuildPrograms();
    const auto buildGrid = [&](float farDepth, ClusterReadback readback) -> std::shared_ptr<ClusterLightGrid> {
        return clusterPrograms ? addClusterLightPasses(renderContext_, *clusterPrograms, rg, localLights, view, targetExtent(),
            Camera::nearPlane, farDepth, options.localLighting.indexCapacity, readback) : nullptr;
    };
    if (canBuildClusters) {
        result.grid = buildGrid(Camera::farPlane, ClusterReadback::Metrics);
        if (result.grid) {
            localLightStats_.clusterDimensions = result.grid->dimensions;
            localLightStats_.indexCapacity = result.grid->indexCapacity;
        } else {
            localLightStats_.fallback = LocalLightingFallback::GridUnavailable;
            localShadows = planLocalShadows(localLights, options.localShadows, maxShadowExtent);
        }
    }
    if (canBuildVolumeClusters) {
        // 只有覆盖雾距的表面灯表才能复用。扩大的范围用独立灯表，保留表面簇边界和索引预算。
        const float fogFar = (std::max)(Camera::farPlane, options.analyticFog.maxDistance);
        result.volumeGrid = canBuildClusters && fogFar == Camera::farPlane ? result.grid : buildGrid(fogFar, ClusterReadback::None);
    }
    result.local = addLocalShadowPass(localShadows, renderQueue, rg);
    localShadowStats_.requestedTiles = localShadows.stats.requestedTiles;
    localShadowStats_.budgetRejectedTiles = localShadows.stats.budgetRejectedTiles;
    result.shadows = std::move(localShadows);
    return result;
}

enum class ForwardQueue { Opaque, Transparent, Both, Weighted };

// 帧图延迟执行。普通、透射和加权队列共用一份绘制输入，不借用建图函数的局部变量。
struct MeshRenderer::ForwardPass {
    MeshRenderer& owner;
    CameraView view;
    Precipitation precipitation;
    std::shared_ptr<RenderQueue> renderQueue;
    const DirectionLight* mainLight;
    glm::mat4 lightSpaceMatrix;
    ShadowInput shadowTarget, shadowAtlas;
    std::optional<DirectionalShadowCascades> cascades;
    float timeSeconds;
    SceneStyleSettings style;
    float overcast;
    LocalLights localLights;
    LocalLightingPlan lightingPlan;
    float materialMipBias;
    ScreenSpaceAoOutput ao;
    std::shared_ptr<WeightedMaterialPlan> weighted;

    std::vector<RenderGraphResourceAccess> lightingInputs() const {
        const auto& lighting = lightingPlan;
        using Access = RenderGraphResourceAccess;
        std::vector<Access> lightingResources;
        precipitation.declareRead(lightingResources);
        // 静止视图可直接采样已初始化的导入。计划重画的视图必须等到本帧写入成功。
        for (const auto& shadow : {shadowTarget, shadowAtlas, lighting.local}) {
            if (shadow.handle.isValid()) lightingResources.push_back(shadow.tilesToRender ?
                Access::sampleIfWritten(shadow.handle) : Access::sampleIfAvailable(shadow.handle));
        }
        if (lighting.grid) {
            lightingResources.push_back(Access::readFragmentStorageIfAvailable(lighting.grid->parameters.handle, lighting.grid->parameters.range(), true));
            lightingResources.push_back(Access::readFragmentStorageIfAvailable(lighting.grid->lights.handle, lighting.grid->lights.range(), true));
            lightingResources.push_back(Access::readFragmentStorageIfAvailable(lighting.grid->spans.handle, lighting.grid->spans.range()));
            lightingResources.push_back(Access::readFragmentStorageIfAvailable(lighting.grid->indices.handle, lighting.grid->indices.range()));
        }
        return lightingResources;
    }

    void record(RenderContext* renderContext, const RenderGraphPassInputs& inputs, FrameBufferInfo& target,
        ForwardQueue queue, RenderGraphResourceHandle transmission, const TransparentFogInputs& fogInputs) const {
        const auto* shadowDepth = inputs.sampledTexture(shadowTarget.handle);
        const auto* cascadeAtlas = inputs.sampledTexture(shadowAtlas.handle);
        const auto* cascadePlan = cascades ? &*cascades : nullptr;
        const auto* localAtlas = inputs.sampledTexture(lightingPlan.local.handle);
        if (localAtlas) {
            owner.localShadowStats_.atlasExtent = lightingPlan.shadows.stats.atlasExtent;
            owner.localShadowStats_.renderedTiles = lightingPlan.local.tilesToRender;
            owner.localShadowStats_.reusedTiles = static_cast<std::uint32_t>(lightingPlan.shadows.tiles.size()) - lightingPlan.local.tilesToRender;
        }
        const ClusteredMaterialShaders* activeClusters = nullptr;
        const bool weightedPass = queue == ForwardQueue::Weighted;
        const auto& clusterPrograms = weightedPass ? weighted->clustered : lightingPlan.clusteredShaders;
        if (lightingPlan.grid && !clusterPrograms.empty()) {
            if (bindClusteredLights(*renderContext, *lightingPlan.grid, inputs, clusterPrograms)) activeClusters = &clusterPrograms;
            else {
                auto& stats = weightedPass ? weighted->recordedLights : owner.localLightStats_;
                stats.fallback = LocalLightingFallback::BindingUnavailable;
            }
        }

        const auto fogBindings = prepareTransparentFog(inputs, fogInputs, view, owner.sceneFogStatus_, owner.froxelFogStats_);
        const auto* addresses = lightingPlan.grid ? &lightingPlan.grid->addressContract : nullptr;
        const ForwardLighting lighting{view, mainLight, lightSpaceMatrix, owner.iblSystem_.get(), shadowDepth,
            cascadeAtlas, cascadePlan, localLights, lightingPlan.shadows, localAtlas};
        if (weightedPass) {
            renderContext->setDepthStencilState({true, false});
            renderItemsWithMaterials(renderContext, owner.assetManager_, lighting, owner.defaultLitShader,
                {renderQueue->items, weighted->weightedOrder}, materialMipBias, false,
                {nullptr, &fogBindings, addresses, &weighted->fogDraws, false, timeSeconds, style, overcast},
                activeClusters, weighted->recordedLights, &weighted->fixed);
            return;
        }
        const auto drawItems = [&](const RenderOrder& order, bool writeDepth, bool useAo, const Texture2D* background) {
            renderContext->setDepthStencilState({true, writeDepth});
            owner.transparentTransmissionDraws_ += renderItemsWithMaterials(renderContext, owner.assetManager_, lighting,
                owner.defaultLitShader, {renderQueue->items, order}, materialMipBias, useAo,
                {background, writeDepth ? nullptr : &fogBindings, addresses, &owner.transparentFogDraws_,
                    writeDepth && target.colorAttachments.size() == 4, timeSeconds, style, overcast,
                    writeDepth ? &precipitation : nullptr, &inputs}, activeClusters, owner.localLightStats_, nullptr,
                writeDepth ? renderQueue.get() : nullptr);
        };
        if (queue != ForwardQueue::Transparent) {
            if (!renderQueue->skyboxOrder.empty()) {
                // 局部顶点就是世界方向。去掉视图平移并令 clip.z = clip.w，
                // 保留投影的 XY、宽高比和本帧抖动，避免盒角落在远裁面外。
                auto sky = lighting;
                sky.view.position = glm::vec3(0.f);
                sky.view.view = glm::mat4(glm::mat3(view.view));
                for (int column = 0; column < 4; ++column)
                    sky.view.projection[column][2] = view.projection[column][3];
                // 同一轮前向先写天空颜色。保留深度清屏值，让前景、雾和时域重建按背景处理。
                renderContext->setDepthStencilState({false, false});
                renderItemsWithMaterials(renderContext, owner.assetManager_, sky, owner.defaultLitShader,
                    {renderQueue->items, renderQueue->skyboxOrder}, materialMipBias, false,
                    {nullptr, nullptr, nullptr, nullptr, target.colorAttachments.size() == 4, timeSeconds, style, overcast},
                    nullptr, owner.localLightStats_, nullptr, renderQueue.get());
            }
            const auto* occlusion = inputs.sampledTexture(ao.full);
            if (occlusion) {
                runRenderCommand("Apply screen-space AO", [&] {
                    owner.ambientOcclusionApplied_ = renderContext->bindPassTexture2D(screenSpaceInputSlot, *occlusion);
                });
            }
            drawItems(renderQueue->opaqueOrder, true, owner.ambientOcclusionApplied_, nullptr);
        }
        // 透明队列沿用从远到近的顺序，只测试不透明深度。
        if (queue != ForwardQueue::Opaque && !renderQueue->transparentOrder.empty()) {
            const auto& sorted = owner.weightedTransparencyDraws_ ? weighted->sortedOrder : renderQueue->transparentOrder;
            drawItems(sorted, false, false, inputs.sampledTexture(transmission));
            renderContext->setDepthStencilState({true, true});
        }
        if (owner.localLightStats_.clusteredDraws) owner.localLightStats_.applied = LocalLightingMode::Clustered;
        if (owner.localLightStats_.fixedDraws || !owner.localLightStats_.clusteredDraws) {
            owner.localLightStats_.clippedPointLights = localLights.pointCount - localLights.fixedPointCount();
            owner.localLightStats_.clippedSpotLights = localLights.data.size() - localLights.pointCount - localLights.fixedSpotCount();
        } else {
            owner.localLightStats_.clippedPointLights = 0;
            owner.localLightStats_.clippedSpotLights = 0;
        }
    }

    RenderGraphPassResult draw(RenderContext* context, const RenderGraphPassInputs& inputs, FrameBufferInfo& target,
        ForwardQueue queue, RenderGraphResourceHandle transmission, const TransparentFogInputs& fogInputs) const {
        if (!context->beginRendering(target)) return RenderGraphPassResult::Skipped;
        const char* name = queue == ForwardQueue::Weighted ? "scene weighted material draws" : "scene pass";
        const bool success = recordAndEndRendering(*context, name, [&] {
            record(context, inputs, target, queue, transmission, fogInputs);
        });
        return success ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
    }
};


struct MeshRenderer::SurfacePasses {
    SceneNormalRoughnessOutput geometry;
    ScreenSpaceAoOutput ao;
    SceneReflectionTerms terms;
    bool traceReflections;
    bool compositeReflections;
};

MeshRenderer::SurfacePasses MeshRenderer::scheduleSurface(RenderGraph& rg, const ScenePlan& scene,
    const RenderFrameOptions& options, const std::shared_ptr<RenderQueue>& renderQueue, const Precipitation& precipitation,
    const CameraView& view, bool multisampled, float materialMipBias, const CameraView* stableView,
    const CameraView* previousStableView) {
    auto& shaders = assetManager_.getShaderLibrary();
    SceneNormalRoughnessOutput surface;
    const bool wantsReflectionTrace = scene.traceRequested && (!multisampled || scene.sampling.requiresDepth);
    const bool wantsReflectionComposite = wantsReflectionTrace && options.screenSpaceReflection.enabled &&
        !renderQueue->opaqueOrder.empty() && !scene.shadowDebug;
    // SSR 独占法线时，只提交一次几何。AO、诊断和独立导出仍需在反射附件失败时可用。
    SceneReflectionTerms terms;
    if (wantsReflectionComposite && renderContext_.backend() == RenderBackend::OpenGL &&
        !scene.wantsAo && !options.exportNormalRoughness && !options.screenSpaceReflection.exportTrace &&
        !options.screenSpaceReflection.measureTrace) {
        terms = addSceneReflectionTermsPass(rg, shaders, renderQueue, targetExtent(), view, materialMipBias,
            iblSystem_.get(), precipitation, true);
        surface.normalRoughness = terms.normalRoughness;
    }
    if (!surface.normalRoughness.isValid() &&
        (scene.wantsAo || (!multisampled && options.exportNormalRoughness) || wantsReflectionTrace)) {
        // 独立导出的法线必须能单独分配失败，不影响调用方读取速度。
        const bool shareVelocity = !multisampled && !options.exportNormalRoughness && options.needsSceneVelocity() &&
            renderContext_.backend() == RenderBackend::OpenGL;
        surface = addSceneNormalRoughnessPass(rg, shaders, renderQueue, targetExtent(), view, materialMipBias,
            scene.wantsAo, precipitation, stableView, shareVelocity ? previousStableView : nullptr);
    }
    ScreenSpaceAoOutput ao;
    if (scene.wantsAo && surface.depth.isValid()) {
        if (!fullscreenQuad_) fullscreenQuad_ = createFullscreenQuad(renderContext_);
        if (fullscreenQuad_) {
            ao = addScreenSpaceAoPasses(rg, shaders, *fullscreenQuad_, surface, targetExtent(), view,
                options.screenSpaceAo);
        }
    }
    return {surface, ao, terms, wantsReflectionTrace && surface.normalRoughness.isValid(), wantsReflectionComposite};
}

// 建图阶段持有当前附件句柄。提前解析会同时替换三者，后续透明和雾必须读取新版本。
// 延迟执行的绘制只捕获 ForwardPass 快照和持久目标，不持有本阶段对象。
struct MeshRenderer::ForwardStage {
    RenderGraph& rg;
    std::shared_ptr<const ForwardPass> forward;
    RenderGraphResourceHandle sceneTarget;
    RenderGraphResourceHandle bloomMask;
    RenderGraphResourceHandle depth;
    std::vector<RenderGraphResourceAccess> lightingResources = forward->lightingInputs();

    RenderGraphPassHandle addForwardPass(const char* name, FrameBufferInfo& target, ForwardQueue queue,
        const RenderGraphFramebufferViews& capture,
        RenderGraphResourceHandle transmission = {}, TransparentFogInputs fogInputs = {}) const {
        using Access = RenderGraphResourceAccess;
        const auto& ao = forward->ao;
        auto resources = lightingResources;
        resources.push_back(Access::colorAttachment(sceneTarget, target.colorAttachments[0]));
        resources.push_back(Access::colorAttachment(bloomMask, target.colorAttachments[1]));
        resources.push_back(Access::depthAttachment(depth, target.depthStencilAttachment,
            queue == ForwardQueue::Transparent ? DepthAttachmentUse::TestOnly : DepthAttachmentUse::Write));
        if (ao.full.isValid() && queue != ForwardQueue::Transparent) resources.push_back(Access::sampleIfWritten(ao.full));
        if (transmission.isValid()) resources.push_back(Access::sampleIfWritten(transmission));
        declareTransparentFogInputs(resources, fogInputs);
        for (const auto color : capture.colors) resources.emplace_back(color, TextureAccess::ColorAttachment);
        return rg.addPass(name, std::move(resources),
            [forward = forward, &rg = rg, &target, queue, transmission, capture, fogInputs = std::move(fogInputs)](RenderContext* context,
                const RenderGraphPassInputs& inputs) {
                if (!capture.colors.empty()) {
                    if (const auto* outlineTarget = rg.framebufferTarget(capture.framebuffer)) {
                        FrameBufferInfo combined;
                        combined.colorAttachments = target.colorAttachments;
                        combined.depthStencilAttachment = target.depthStencilAttachment;
                        combined.area = target.area;
                        for (auto attachment : outlineTarget->framebuffer().colorAttachments) {
                            attachment.attachment = static_cast<unsigned>(combined.colorAttachments.size());
                            combined.colorAttachments.push_back(attachment);
                        }
                        return forward->draw(context, inputs, combined, queue, transmission, fogInputs);
                    }
                }
                return forward->draw(context, inputs, target, queue, transmission, fogInputs);
            });
    }

    FroxelFogGrid scheduleFog(const ScenePlan& scene, const RenderFrameOptions& options, const RenderFrameInput& input,
        FroxelTemporalHistory* fogHistory, const FrameBufferInfo& framebuffer, ScenePassOutput& output) const {
        auto& owner = forward->owner;
        auto& shaders = owner.assetManager_.getShaderLibrary();
        const auto& view = forward->view;
        const auto& lighting = forward->lightingPlan;
        const auto& shadowTarget = forward->shadowTarget;
        const auto& shadowAtlas = forward->shadowAtlas;
        FroxelFogGrid fogGrid;
        if (!options.froxelFog.enabled) owner.froxelFog_.reset();
        if (owner.froxelFog_) owner.froxelFog_->trimImagesToBudget(options.froxelFog.imageBudgetBytes);
        if (scene.wantsFroxelFog) {
            if (!owner.froxelFog_) owner.froxelFog_ = std::make_unique<FroxelFog>();
            fogGrid = owner.froxelFog_->schedule(rg, owner.renderContext_, shaders, view, owner.targetExtent(), scene.fog ? &*scene.fog : nullptr,
                options.analyticFog.maxDistance, options.time, input.fogMedia, options.froxelFog,
                {forward->mainLight, shadowTarget.handle, shadowAtlas.handle, forward->lightSpaceMatrix,
                    forward->cascades ? &*forward->cascades : nullptr,
                    shadowTarget.tilesToRender == 0, shadowAtlas.tilesToRender == 0},
                lighting.volumeGrid, {lighting.local.handle, &lighting.shadows, lighting.local.tilesToRender != 0}, fogHistory, owner.froxelFogStats_);
        }
        if (scene.fog || fogGrid.composite) {
            if (!owner.fullscreenQuad_) owner.fullscreenQuad_ = createFullscreenQuad(owner.renderContext_);
            if (owner.fullscreenQuad_) {
                if (owner.fogFramebuffer_.colorAttachments.empty()) {
                    owner.fogFramebuffer_.colorAttachments = framebuffer.colorAttachments;
                    for (auto& attachment : owner.fogFramebuffer_.colorAttachments) attachment.action = AttachmentAction::Load;
                }
                addSceneFogPass(rg, shaders, *owner.fullscreenQuad_, owner.fogFramebuffer_, sceneTarget, bloomMask, depth, view, scene.fog, fogGrid,
                    owner.sceneFogStatus_, owner.froxelFogStats_);
                output.fogDebug = addFroxelDebugSlice(rg, shaders, *owner.fullscreenQuad_, fogGrid, options.froxelFog.debugView,
                    options.froxelFog.debugSlice, owner.froxelFogStats_);
            }
        }
        output.globalFog = scene.fog;
        output.fogStatus = &owner.sceneFogStatus_;
        output.integratedFog = fogGrid.integrated;
        return fogGrid;
    }

    void scheduleTransparency(const FrameBufferInfo& framebuffer, RenderGraphResourceHandle transmission,
        const TransparentFogInputs& fogInputs) const {
        auto& owner = forward->owner;
        auto& shaders = owner.assetManager_.getShaderLibrary();
        auto& transparentFramebuffer = owner.transparentFramebuffer_;
        const auto& weighted = forward->weighted;
        if (transparentFramebuffer.colorAttachments.empty()) {
            transparentFramebuffer.colorAttachments = framebuffer.colorAttachments;
            for (auto& attachment : transparentFramebuffer.colorAttachments) attachment.action = AttachmentAction::Load;
            transparentFramebuffer.depthStencilAttachment = framebuffer.depthStencilAttachment;
            transparentFramebuffer.depthStencilAttachment.action = AttachmentAction::Load;
        }
        if (weighted) {
            if (!owner.fullscreenQuad_) owner.fullscreenQuad_ = createFullscreenQuad(owner.renderContext_);
            auto weightedInputs = lightingResources;
            declareTransparentFogInputs(weightedInputs, fogInputs);
            if (owner.fullscreenQuad_) addWeightedTransparency(rg, shaders, *owner.fullscreenQuad_, sceneTarget, bloomMask, depth,
                transparentFramebuffer, std::move(weightedInputs),
                [forward = forward, fogInputs](RenderContext* context, const RenderGraphPassInputs& inputs, FrameBufferInfo& target) {
                    return forward->draw(context, inputs, target, ForwardQueue::Weighted, {}, fogInputs);
                },
                [&owner, weighted] {
                    owner.weightedTransparencyDraws_ = static_cast<std::uint32_t>(weighted->weightedOrder.size());
                    owner.transparentFogDraws_ += weighted->fogDraws;
                    owner.localLightStats_.fixedDraws += weighted->recordedLights.fixedDraws;
                    owner.localLightStats_.clusteredDraws += weighted->recordedLights.clusteredDraws;
                    if (weighted->recordedLights.fallback != LocalLightingFallback::None)
                        owner.localLightStats_.fallback = weighted->recordedLights.fallback;
                });
        }
        addForwardPass("sceneTransparent", transparentFramebuffer, ForwardQueue::Transparent, {}, transmission, fogInputs);
    }
};

ScenePassOutput MeshRenderer::render(const RenderFrameInput& input, const CameraView& view,
    RenderGraph& rg, const RenderFrameOptions& options, float materialMipBias, const CameraView* stableView,
    FroxelTemporalHistory* fogHistory, glm::vec2 displayPixelsPerScenePixel, const CameraView* previousStableView) {
    resetFrameStats(options);
    if (!hasValidTarget()) return {};
    // 前向 PBR 阶段使用场景数据、材质数据和共享的 MeshResource 提交绘制。
    updateEnvironment(input.environmentHdrPath);
    auto& shaders = assetManager_.getShaderLibrary();
    const auto* mainLight = input.directionalLight && input.directionalLight->isActive() ? input.directionalLight : nullptr;
    auto localLights = collectLocalLights(input);
    const bool wantsLocalAtlas = std::any_of(localLights.data.begin(), localLights.data.end(), [](const LocalLightData& light) {
        return light.castShadows != 0;
    });
    const bool directionalShadows = mainLight && mainLight->shadowSettings.width > 0 && mainLight->shadowSettings.height > 0;
    const bool localCasters = wantsLocalAtlas && options.localShadows.tileBudget && options.localShadows.tileResolution;
    auto renderQueue = buildRenderQueue(input, view, options, directionalShadows || localCasters);
    glm::mat4 lightSpaceMatrix(1.0f);
    const auto& shadowView = stableView ? *stableView : view;
    const auto plan = mainLight ? planDirectionalShadows(shadowView, mainLight->getDirection(),
        mainLight->shadowSettings, *renderQueue) : DirectionalShadowPlan{};
    const auto shadowTarget = addShadowPass(mainLight, plan.single, renderQueue, rg, lightSpaceMatrix);
    const auto& cascades = plan.cascades;
    if (!cascades) {
        shadowCascadeAtlas_.reset();
        cascadeShadowCache_.clear();
    }
    const auto shadowAtlas = cascades ? addCascadeShadowPass(*cascades, mainLight->shadowSettings.width,
        mainLight->shadowSettings.height, renderQueue, rg) : ShadowInput{};
    const auto scene = planScene(input, view, options, mainLight, *renderQueue, !localLights.data.empty());
    auto& drawTarget = selectSceneTarget(options.sceneSamples, scene.sampling.constraint);
    const bool multisampled = &drawTarget != sceneTarget_.get();
    auto lighting = scheduleLocalLighting(rg, view, options, renderQueue, localLights, wantsLocalAtlas, scene.canBuildVolumeClusters);
    drawTarget.framebuffer().colorAttachments.front().clearColor = options.clearColor;
    const auto sceneTarget = rg.importTexture(multisampled ? "scene.msaa.hdr" : "scene.hdr", *drawTarget.colorTexture());
    const auto bloomMask = rg.importTexture(multisampled ? "scene.msaa.bloomMask" : "scene.bloomMask", *drawTarget.colorTexture(1));
    const auto depth = rg.importTexture(multisampled ? "scene.msaa.depth" : "scene.depth", *drawTarget.depthTexture());
    const auto precipitation = addPrecipitationPass(options, view.position, renderQueue, rg);
    const auto surfaces = scheduleSurface(rg, scene, options, renderQueue, precipitation,
        view, multisampled, materialMipBias, stableView, previousStableView);
    const bool canSampleDepth = !multisampled || scene.sampling.canResolveDepth;
    const auto weighted = !canSampleDepth || scene.shadowDebug ? nullptr :
        prepareWeightedMaterialPlan(renderContext_, shaders, *renderQueue, lighting.clusteredShaders, lighting.grid.get());
    float maxToonWidth = 0.f;
    if (!multisampled && !scene.shadowDebug) {
        for (const auto index : renderQueue->opaqueOrder) {
            const auto& item = renderQueue->items[index];
            maxToonWidth = std::max(maxToonWidth, item.material->effectiveToonOutlineWidth());
        }
    }
    if (maxToonWidth > 0.f && !fullscreenQuad_) fullscreenQuad_ = createFullscreenQuad(renderContext_);
    const auto toonCapture = maxToonWidth > 0.f && fullscreenQuad_
        ? createToonOutlineCapture(rg, renderContext_, targetExtent()) : RenderGraphFramebufferViews{};
    const bool wantsToonOutline = !toonCapture.colors.empty();

    const auto forward = std::make_shared<ForwardPass>(ForwardPass{*this, view, precipitation, renderQueue,
        mainLight, lightSpaceMatrix, shadowTarget, shadowAtlas, cascades,
        std::isfinite(options.time) ? options.time : 0.f, options.sceneStyle, options.outdoorOvercast,
        std::move(localLights), std::move(lighting), materialMipBias, surfaces.ao, weighted});
    ForwardStage stage{rg, forward, sceneTarget, bloomMask, depth};

    const bool wantsTransmission = canSampleDepth && std::any_of(renderQueue->transparentOrder.begin(),
        renderQueue->transparentOrder.end(), [&](std::size_t index) {
            const auto& item = renderQueue->items[index];
            return item.material && item.material->hasTransmission() && item.shader().name == ShaderLibrary::DefaultLitShaderName();
        });
    const auto resolve = scene.sampling.resolve(multisampled, wantsTransmission || weighted);
    const bool resolveOpaque = resolve == SceneResolve::AfterOpaque;
    const bool exportOpaque = resolve != SceneResolve::AfterScene && options.exportOpaqueColor;
    const bool needsOpaqueBackground = resolveOpaque || exportOpaque || surfaces.traceReflections ||
        surfaces.ao.full.isValid() || wantsTransmission || weighted || scene.fog || scene.hasVolumePath || wantsToonOutline;
    const bool splitTransparency = needsOpaqueBackground && !renderQueue->transparentOrder.empty();
    auto scenePass = stage.addForwardPass(splitTransparency ? "sceneOpaque" : "scenePass", drawTarget.framebuffer(),
        splitTransparency ? ForwardQueue::Opaque : ForwardQueue::Both, toonCapture);
    ScenePassOutput output;
    output.precipitation = precipitation;
    if (multisampled) output.multisampledHdr = stage.sceneTarget;
    if (resolveOpaque)
        scenePass = addSceneResolve(rg, drawTarget, *sceneTarget_, scenePass, stage.sceneTarget, stage.bloomMask, &stage.depth);
    auto& compositeTarget = resolveOpaque ? *sceneTarget_ : drawTarget;
    auto& framebuffer = compositeTarget.framebuffer();
    output.hdr = stage.sceneTarget;
    output.normalRoughness = surfaces.geometry.normalRoughness;
    output.velocity = surfaces.geometry.velocity;
    if (exportOpaque) output.opaqueColor = addOpaqueColorSnapshot(rg, stage.sceneTarget, scenePass, compositeTarget);
    if (resolve != SceneResolve::AfterScene && (options.exportDepthHierarchy || surfaces.traceReflections)) {
        if (!sceneDepthHierarchy_)
            sceneDepthHierarchy_ = std::make_unique<SceneTextureHierarchy>(SceneTextureHierarchy::Kind::ViewDepth);
        output.depthHierarchy = sceneDepthHierarchy_->addPasses(rg, renderContext_, shaders, stage.depth, view.projection);
    } else {
        sceneDepthHierarchy_.reset();
    }
    if (surfaces.traceReflections && output.depthHierarchy.isValid()) {
        addReflectionPasses(rg, output, view, renderQueue, options.screenSpaceReflection, materialMipBias, surfaces.compositeReflections, surfaces.terms);
    } else {
        screenSpaceReflection_.reset();
    }
    // 折射背景在雾合成前准备。透明物体按自身深度应用雾。
    if (wantsToonOutline) {
        if (toonOutlineFramebuffer_.colorAttachments.empty()) {
            toonOutlineFramebuffer_.colorAttachments = {framebuffer.colorAttachments.front()};
            toonOutlineFramebuffer_.colorAttachments.front().action = AttachmentAction::Load;
        }
        addToonOutline(rg, shaders, *fullscreenQuad_, toonCapture, view, displayPixelsPerScenePixel,
            maxToonWidth, stage.sceneTarget, stage.depth, toonOutlineFramebuffer_);
    }
    RenderGraphResourceHandle transmission;
    if (wantsTransmission) {
        if (!fullscreenQuad_) fullscreenQuad_ = createFullscreenQuad(renderContext_);
        if (fullscreenQuad_) transmission = addTransmissionInput(rg, shaders, *fullscreenQuad_, stage.sceneTarget, stage.depth, view);
    }
    const auto fogGrid = stage.scheduleFog(scene, options, input, fogHistory, framebuffer, output);
    if (splitTransparency)
        stage.scheduleTransparency(framebuffer, transmission, {scene.fog, fogGrid, targetExtent()});
    if (options.debugLightMarkers && (mainLight || !input.pointLights.empty() || !input.spotLights.empty())) {
        addLightDebugPass(input, view, rg, compositeTarget, stage.sceneTarget, stage.depth);
    }
    if (resolve == SceneResolve::AfterScene) {
        addSceneResolve(rg, drawTarget, *sceneTarget_, scenePass, output.hdr, stage.bloomMask, nullptr);
    } else {
        output.singleSampleDepth = stage.depth;
        if (scene.billboards) output.billboards = input.billboards;
        if (options.needsSceneVelocity() || options.usesShutterBlur()) output.surfaceQueue = renderQueue;
    }
    output.emissiveMask = stage.bloomMask;
    output.clusterLights = forward->lightingPlan.grid;
    output.ambientOcclusion = surfaces.ao.full;
    output.ambientOcclusionHalf = surfaces.ao.half;
    output.screenSpaceAoAlgorithm = surfaces.ao.algorithm;
    return output;
}

void MeshRenderer::handleUnwrittenScene(const RenderGraph& graph, const ScenePassOutput& output) {
    if (!graph.wasWritten(output.multisampledHdr)) return;
    // 渲染图仍引用这些附件，等下一帧选择渲染目标时再释放。
    resolveFailed_ = true;
    Logger::Error("Scene MSAA resolve did not write a frame. Falling back to 1x until the request or size changes.");
}

void MeshRenderer::addLightDebugPass(const RenderFrameInput& input, const CameraView& view, RenderGraph& graph,
    RenderTarget& colorTarget, RenderGraphResourceHandle sceneResource, RenderGraphResourceHandle sceneDepth) {
    if (!lightDebugShader) {
        lightDebugShader = assetManager_.getShaderLibrary().getPassStrict(
            ShaderHandle(ShaderLibrary::LightDebugShaderName()), ShaderPassType::Debug);
        if (!lightDebugShader) return;
    }
    // 同一 MSAA 档位下开启雾或反射也会改变标记的目标。
    if (!lightDebugFramebuffer_.colorAttachments.empty() &&
        lightDebugFramebuffer_.colorAttachments.front().texture != colorTarget.colorTexture()) lightDebugFramebuffer_ = {};
    if (lightDebugFramebuffer_.colorAttachments.empty()) {
        auto& framebuffer = colorTarget.framebuffer();
        if (framebuffer.colorAttachments.empty() || !framebuffer.depthStencilAttachment.texture) {
            Logger::Warn("Light debug pass skipped: scene color or depth attachment unavailable.");
            return;
        }
        auto color = framebuffer.colorAttachments.front();
        color.action = AttachmentAction::Load;
        lightDebugFramebuffer_.colorAttachments.push_back(color);
        lightDebugFramebuffer_.depthStencilAttachment = framebuffer.depthStencilAttachment;
        lightDebugFramebuffer_.depthStencilAttachment.action = AttachmentAction::Load;
    }

    if (!lightDebugGeometry_) {
        GeometryDesc desc;
        desc.vertexCount = 36;
        desc.layout.strideBytes = 8 * sizeof(float);
        desc.layout.attributes = {{0, 3, 0}, {1, 3, 3 * sizeof(float)}, {2, 2, 6 * sizeof(float)}};
        lightDebugGeometry_ = renderContext_.createGeometry(desc, cubeVertices);
        if (!lightDebugGeometry_) return;
    }

    const auto* direction = input.directionalLight;
    auto pointLights = input.pointLights;
    pointLights.insert(pointLights.end(), input.spotLights.begin(), input.spotLights.end());
    graph.addPass("lightDebugPass",
        {RenderGraphResourceAccess::colorAttachment(sceneResource, lightDebugFramebuffer_.colorAttachments.front()),
            RenderGraphResourceAccess::depthAttachment(sceneDepth, lightDebugFramebuffer_.depthStencilAttachment,
                DepthAttachmentUse::TestOnly)},
        [this, direction, pointLights, view](RenderContext* context) {
            if (!context->beginRendering(lightDebugFramebuffer_)) return RenderGraphPassResult::Skipped;
            const bool success = recordAndEndRendering(*context, "light debug pass", [&] {
                DepthStencilState depth;
                depth.depthTest = true;
                depth.depthWrite = false;
                context->setDepthStencilState(depth);

                GraphicsPipeline pipeline;
                pipeline.shader = lightDebugShader.get();
                context->bindPipeline(pipeline);
                auto& shader = *lightDebugShader;
                shader.setMat4("projection", view.projection);
                shader.setMat4("view", view.view);
                shader.setFloat("lightVisualIntensity", 4.0f);

                const auto drawMarker = [&](const Light& light, const glm::vec3& position, float size) {
                    auto model = glm::translate(glm::mat4(1.0f), position);
                    model = glm::scale(model, glm::vec3(size));
                    shader.setMat4("model", model);
                    shader.setVec3("lightColor", light.getColor());
                    context->draw(*lightDebugGeometry_, 0, 36);
                };
                if (direction) {
                    drawMarker(*direction, direction->getDirection() * -80.0f, 3.0f);
                }
                for (const PointLight* point : pointLights) {
                    if (point) drawMarker(*point, point->getPosition(), 0.1f);
                }
            });
            return success ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
}

bool MeshRenderer::hasValidTarget() const {
    return sceneTarget_ && sceneTarget_->isValid();
}

glm::ivec2 MeshRenderer::targetExtent() const {
    return sceneTarget_ ? glm::ivec2(sceneTarget_->width(), sceneTarget_->height()) : glm::ivec2(0);
}

MeshRenderer::~MeshRenderer() = default;
NAMESPACE_END
