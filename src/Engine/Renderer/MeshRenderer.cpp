#include "MeshRenderer.h"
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

static Shader* resolveMaterialShader(AssetManager& assetManager, const RenderItem& item, const std::shared_ptr<Shader>& fallbackShader) {
    if (item.deformation || item.material->shadingModel == ShadingModel::Toon) {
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
static bool supportsScreenSpaceAo(ShaderLibrary& shaders, const std::vector<RenderItem>& items) {
    const RenderItem* previous = nullptr;
    for (const auto& item : items) {
        if (item.shader().name != ShaderLibrary::DefaultLitShaderName()) return false;
        if (previous && previous->sameShader(item)) continue;
        const auto shader = shaders.getPassStrict(item.shader(), ShaderPassType::Forward);
        if (!shader || !screenSpaceInput(shader->programLayout())) return false;
        previous = &item;
    }
    return !items.empty();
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
    std::vector<RenderItem> weightedItems;
    std::vector<RenderItem> sortedItems;
    ClusteredMaterialShaders fixed;
    ClusteredMaterialShaders clustered;
    LocalLightStats recordedLights;
    std::uint32_t fogDraws = 0;
};

static std::shared_ptr<WeightedMaterialPlan> prepareWeightedMaterialPlan(RenderContext& context, ShaderLibrary& shaders,
    const RenderQueue& queue, const ClusteredMaterialShaders& regularClusters, const ClusterLightGrid* grid) {
    const auto wantsWeighted = [](const RenderItem& item) {
        return item.material && item.material->usesWeightedTransparency() && item.shader().name == ShaderLibrary::DefaultLitShaderName();
    };
    if (std::none_of(queue.transparentItems.begin(), queue.transparentItems.end(), wantsWeighted) ||
        !context.supportsColorAttachmentBlend(TextureFormat::RGBA32_Float)) return {};

    auto plan = std::make_shared<WeightedMaterialPlan>();
    for (const auto& item : queue.transparentItems) {
        if (!wantsWeighted(item)) {
            plan->sortedItems.push_back(item);
            continue;
        }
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
        auto& items = compatible ? plan->weightedItems : plan->sortedItems;
        items.push_back(item);
    }
    return plan->weightedItems.empty() ? nullptr : plan;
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
    const auto prepare = [&](const std::vector<RenderItem>& items) {
        const RenderItem* previous = nullptr;
        for (const auto& item : items) {
            if (item.shader().name != ShaderLibrary::DefaultLitShaderName()) continue;
            if (previous && previous->sameShader(item)) continue;
            previous = &item;
            // 天空只用太阳方向。编译器会移除所有局部灯表，不能按分簇光照的缓冲接口反射。
            if (std::find(item.shader().defines.begin(), item.shader().defines.end(), "MATERIAL_OUTDOOR_SKY") !=
                item.shader().defines.end()) continue;
            const auto [position, inserted] = variants.try_emplace(item.shader().defines);
            if (inserted) position->second = shaders.getClusteredLightingVariant(item.shader(), clusterAddressContract);
        }
    };
    prepare(queue.opaqueItems);
    prepare(queue.transparentItems);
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
    shader.use();
    ShaderFrameParameters frame;
    frame.projection = view.projection;
    frame.view = view.view;
    frame.cameraPosition = view.position;
    frame.lightSpace = lightSpaceMatrix;
    shader.bindFrameParameters(frame);
    shader.setVec3("light.direction", mainLight ? mainLight->getDirection() : glm::vec3(0.0f, -1.0f, 0.0f));
    shader.setVec3("light.color", mainLight ? mainLight->getColor() : glm::vec3(0.0f));
    shader.setFloat("light.intensity", mainLight ? mainLight->getIntensity() : 0.0f);

    shader.setVec3("ambient", 0.3f, 0.3f, 0.3f);
    shader.setVec3("diffuse", 0.6f, 0.6f, 0.6f);
    shader.setVec3("specular", 1.0f, 1.0f, 1.0f);
    shader.setVec3("objectColor", 1.0f, 1.0f, 1.0f);
    shader.setVec3("ambientColor", 0.03f, 0.03f, 0.03f);
    shader.setFloat("shininess", 32.0f);
    shader.setBool("isMirror", false);
    shader.setBool("isGlass", false);
    shader.setBool("receiveShadows", true);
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
};

static std::uint32_t renderItemsWithMaterials(RenderContext* renderContext, AssetManager& assetManager,
    const CameraView& view, const DirectionLight* mainLight, const glm::mat4& lightSpaceMatrix,
    GraphicsPipeline basePipeline, const std::shared_ptr<Shader>& fallbackShader, const IBLSystem* iblSystem,
    const std::vector<RenderItem>& items, const Texture2D* shadowDepth, const Texture2D* cascadeAtlas,
    const DirectionalShadowCascades* cascades, const LocalLights& localLights, const LocalShadowPlan& localShadows,
    const Texture2D* localAtlas, float materialMipBias, bool screenSpaceAo, const ForwardDrawEffects& effects,
    const ClusteredMaterialShaders* clusteredShaders, LocalLightStats& lightStats,
    const ClusteredMaterialShaders* weightedShaders = nullptr, const RenderQueue* opaqueQueue = nullptr) {
    // RenderQueue 已按着色器、材质和网格排序。连续使用同一着色器时，可复用本阶段的公共状态。
    Shader* boundShader = nullptr;
    const char* screenInputUniform = nullptr;
    bool shadowReady = false;
    std::uint32_t transmissionDraws = 0;
    MaterialSystem::PassBindings materialBindings(materialMipBias);
    std::map<std::tuple<std::vector<std::string>, bool, bool>, std::shared_ptr<Shader>> foggedPrograms;
    const std::string emptyAddress;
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
        if (!shader) shader = weightedShaders ? weightedShaders->at(item.shader().defines).get() :
            resolveMaterialShader(assetManager, item, fallbackShader);
        if (!shader) continue;
        std::shared_ptr<Shader> outlineProgram;
        if (effects.captureToonOutline && item.material->shadingModel == ShadingModel::Toon &&
            item.material->toonOutlineWidth > 0.f) {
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
        if (boundShader != shader) {
            basePipeline.shader = shader;
            renderContext->bindPipeline(basePipeline);
            setupLitShaderCommon(*renderContext, *shader, view, mainLight, lightSpaceMatrix, iblSystem);
            if (shader == fallbackShader.get() || item.shader().name == ShaderLibrary::DefaultLitShaderName()) {
                const auto& style = effects.style;
                const bool enabled = style.mode == SceneStyle::Illustrated || style.mode == SceneStyle::Cel;
                const float strength = enabled && std::isfinite(style.strength) ? std::clamp(style.strength, 0.f, 1.f) : 0.f;
                const float softness = std::isfinite(style.softness) ? std::clamp(style.softness, 0.f, .5f) : .12f;
                shader->setVec3("engineSceneStyle", strength, softness, style.mode == SceneStyle::Cel ? 1.f : 0.f);
                const auto tint = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.f, 1.f) : 1.f; };
                shader->setVec3("engineShadowTint", tint(style.shadowTint.r), tint(style.shadowTint.g), tint(style.shadowTint.b));
            }
            if (std::find(item.shader().defines.begin(), item.shader().defines.end(), "MATERIAL_LAKE") != item.shader().defines.end())
                shader->setFloat("lakeTime", effects.timeSeconds);
            if (foggedShader) effects.fog->setParameters(*shader);
            const auto* layout = shader->programLayout();
            screenInputUniform = screenSpaceInput(layout);
            if (screenInputUniform) {
                shader->setBool("hasEngineScreenSpaceAo", screenSpaceAo);
                shader->setInt(screenInputUniform, screenSpaceAo ? screenSpaceInputSlot : 2);
            }
            renderContext->bindTexture2D(1, shadowDepth);
            const auto filtering = mainLight ? directionalShadowFiltering(mainLight->shadowSettings) : DirectionalShadowFiltering{};
            shader->setInt("directionalShadowFilterRadius", filtering.radius);
            shader->setFloat("directionalShadowConstantBias", filtering.constantBiasTexels);
            shader->setFloat("directionalShadowSlopeBias", filtering.slopeBiasTexels);
            shader->setFloat("directionalShadowDepthPerTexel", shadowDepth ?
                directionalShadowDepthPerTexel(lightSpaceMatrix, shadowDepth->width(), shadowDepth->height()) : 0.f);
            const bool supportsCascades = layout &&
                std::any_of(layout->samplers.begin(), layout->samplers.end(), [](const auto& sampler) {
                    return sampler.name == "directionalCascadeAtlas";
                });
            const bool usesCascades = supportsCascades && cascadeAtlas && cascades;
            if (supportsCascades) {
                constexpr int atlasSlot = 15; // 纹理槽 2–11 供材质使用，12–14 供 IBL 使用。
                renderContext->bindTexture2D(atlasSlot, usesCascades ? cascadeAtlas : nullptr);
                shader->setInt("directionalCascadeAtlas", atlasSlot);
            }
            if (usesCascades) {
                for (std::size_t index = 0; index < cascades->count; ++index) {
                    const auto element = "[" + std::to_string(index) + "]";
                    const auto& cascade = cascades->views[index];
                    shader->setMat4(("directionalCascadeClip" + element).c_str(), cascade.clipFromWorld);
                    shader->setFloat(("directionalCascadeEnd" + element).c_str(), cascade.endDistance);
                    shader->setFloat(("directionalCascadeBlendStart" + element).c_str(), cascade.blendStartDistance);
                    shader->setFloat(("directionalCascadeDepthPerTexel" + element).c_str(),
                        directionalShadowDepthPerTexel(cascade.clipFromWorld, cascadeAtlas->width() / 2, cascadeAtlas->height() / 2));
                }
            }
            shader->setInt("directionalCascadeCount", usesCascades ? static_cast<int>(cascades->count) : 0);
            shader->setBool("visualizeDirectionalCascades", usesCascades && mainLight && mainLight->shadowSettings.visualizeCascades);
            const bool supportsLocalAtlas = layout &&
                std::any_of(layout->samplers.begin(), layout->samplers.end(), [](const auto& sampler) {
                    return sampler.name == "localShadowAtlas";
                });
            if (supportsLocalAtlas) {
                constexpr int localAtlasSlot = 16;
                renderContext->bindTexture2D(localAtlasSlot, localAtlas);
                shader->setInt("localShadowAtlas", localAtlasSlot);
            }
            shader->setInt("localShadowColumns", localAtlas ? localShadows.tilesPerRow : 0);
            if (!clustered) bindFixedLocalLights(*shader, localLights, localAtlas != nullptr);
            if (localAtlas) {
                for (const auto& tile : localShadows.tiles) {
                    const auto element = "[" + std::to_string(tile.index) + "]";
                    shader->setMat4(("localShadowClip" + element).c_str(), tile.clipFromWorld);
                    shader->setFloat(("localShadowDepthScale" + element).c_str(), tile.perspectiveDepthScale);
                }
            }
            shadowReady = shadowDepth || usesCascades;
            boundShader = shader;
        }

        const Material& material = *item.material;
        basePipeline.shader = shader;
        basePipeline.rasterizationState.cullMode = material.doubleSided ? CullMode::None : CullMode::Back;
        basePipeline.rasterizationState.frontFaceDir = glm::determinant(glm::mat3(item.worldMatrix)) < 0.0f ? FrontFaceDir::CW : FrontFaceDir::CCW;
        basePipeline.rasterizationState.blendState.attachmentsBlendState.clear();
        for (unsigned int index = 0; index < 2; ++index) {
            PipelineColorBlendAttachment blend;
            blend.attachment = index;
            if (weightedShaders) {
                blend.blendState = {BlendFactor::One, BlendFactor::One, BlendFactor::One, BlendFactor::One};
            } else {
                blend.blendState.enabled = material.isTransparent();
                blend.blendState.srcColor = BlendFactor::SrcAlpha;
            }
            basePipeline.rasterizationState.blendState.attachmentsBlendState.push_back(blend);
        }
        if (effects.captureToonOutline) {
            auto& blend = basePipeline.rasterizationState.blendState.attachmentsBlendState;
            blend.push_back({2, {}, bool(outlineProgram)});
            blend.push_back({3, {}, bool(outlineProgram)});
        }
        renderContext->bindPipeline(basePipeline);
        materialBindings.bind(*renderContext, item.material, *shader);
        if (outlineProgram) {
            shader->setVec3("toonOutlineColor", material.toonOutlineColor);
            shader->setFloat("toonOutlineWidth", std::min(material.toonOutlineWidth, Material::maxToonOutlineWidth));
        }
        shader->setBool("hasNormalMap", material.hasNormalMap() && item.supportsNormalMapping);
        ShaderObjectParameters object;
        object.model = item.worldMatrix;
        object.receiveShadows = item.receiveShadows && shadowReady;
        shader->setBool("receiveLocalShadows", item.receiveShadows && localAtlas);
        shader->bindObjectParameters(object);
        const bool supportsTransmission = screenInputUniform == screenSpaceInputUniform &&
            item.shader().name == ShaderLibrary::DefaultLitShaderName();
        ScopedTransmissionTexture transmission(*renderContext, supportsTransmission && material.hasTransmission() ? effects.transmission : nullptr);
        if (supportsTransmission) {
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
    graphicsPipeline.shader = defaultLitShader.get();
    PipelineColorBlendAttachment pipelineColorBlendAttachment;
    pipelineColorBlendAttachment.blendState.enabled = false;
    graphicsPipeline.rasterizationState.blendState.attachmentsBlendState.push_back(pipelineColorBlendAttachment);


    graphicsPipeline_DepthMap.shader = depthMapShader.get();
    PipelineColorBlendAttachment pipelineColorBlendAttachment_DepthMap;
    pipelineColorBlendAttachment_DepthMap.blendState.enabled = false;
    graphicsPipeline_DepthMap.rasterizationState.blendState.attachmentsBlendState.push_back(pipelineColorBlendAttachment);
    graphicsPipeline_DepthMap.rasterizationState.cullMode = CullMode::Back;

    

}

RenderTarget& MeshRenderer::selectSceneTarget(std::uint32_t rawRequest) {
    const auto requested = validAttachmentSamples(rawRequest) ? rawRequest : 1u;
    // 无效输入共用单采样目标，但诊断信息要反映本次请求。
    if (requested == 1) {
        sampleFallback_ = rawRequest == 1 ? SceneSampleFallback::None : SceneSampleFallback::InvalidRequest;
    }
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
    for (const auto* target : {shadowTarget_.get(), shadowCascadeAtlas_.get(), localShadowAtlas_.get()})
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
        sceneTarget_ = std::make_unique<RenderTarget>(renderContext_, sceneTargetDescription(width, height, *format));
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

RenderGraphResourceHandle MeshRenderer::addShadowPass(const DirectionLight* light, const CameraView& stableView,
    const std::shared_ptr<RenderQueue>& queue, RenderGraph& graph, glm::mat4& lightSpaceMatrix) {
    if (!light) return {};
    if (!depthMapShader) {
        depthMapShader = assetManager_.getShaderLibrary().getPassStrict(
            ShaderHandle(ShaderLibrary::DepthOnlyShaderName()), ShaderPassType::Shadow);
        graphicsPipeline_DepthMap.shader = depthMapShader.get();
    }
    if (!depthMapShader) return {};

    const auto& settings = light->shadowSettings;
    const auto fittedMatrix = directionalShadowMatrix(stableView, light->getDirection(), settings, *queue);
    if (!fittedMatrix) return {};

    if (!shadowTarget_) {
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
        return {};
    }

    lightSpaceMatrix = *fittedMatrix;

    const auto shadowTarget = graph.importTexture("shadow.depth", *shadowTarget_->depthTexture());
    graph.addPass("shadowPass", {RenderGraphResourceAccess::depthAttachment(shadowTarget,
        shadowTarget_->framebuffer().depthStencilAttachment, DepthAttachmentUse::Write)},
        [this, queue, lightSpaceMatrix](RenderContext* renderContext) {
            return renderShadowView(*renderContext, shadowTarget_->framebuffer(), *queue, lightSpaceMatrix);
        });
    return shadowTarget;
}

RenderGraphPassResult MeshRenderer::renderShadowView(RenderContext& context, FrameBufferInfo& framebuffer,
    const RenderQueue& queue, const glm::mat4& clipFromWorld) {
    if (!context.beginRendering(framebuffer)) return RenderGraphPassResult::Skipped;
    const bool drawn = runRenderCommand("shadow draw", [&] {
        context.setDepthStencilState({true, true});
        // 斜率偏置由接收端按世界纹素计算。深度图只保留处理量化误差的常量偏移。
        graphicsPipeline_DepthMap.rasterizationState.depthBiasSlope = 0.0f;
        graphicsPipeline_DepthMap.rasterizationState.depthBiasConstant = 4.0f;
        graphicsPipeline_DepthMap.rasterizationState.cullMode = CullMode::Back;
        graphicsPipeline_DepthMap.rasterizationState.frontFaceDir = FrontFaceDir::CCW;
        graphicsPipeline_DepthMap.shader = depthMapShader.get();
        context.bindPipeline(graphicsPipeline_DepthMap);
        depthMapShader->setMat4("lightSpaceMatrix", clipFromWorld);
        const Frustum frustum(clipFromWorld);
        MaterialSystem::PassBindings materialBindings;
        const bool standardDepth = context.backend() == RenderBackend::OpenGL &&
            assetManager_.getShaderLibrary().standardShadowRevision(*depthMapShader) != 0;
        bool opaqueDepthBound = false;
        for (std::size_t i = 0; i < queue.shadowCasters.size(); ++i) {
            const auto& item = queue.shadowCasters[i];
            if (!item.meshResource || !item.material || !frustum.intersects(item.worldBounds)) continue;
            auto* shader = depthMapShader.get();
            if (item.deformation) {
                if (!item.deformationShadowShader) throw std::runtime_error("Cannot load deformation depth shader.");
                shader = item.deformationShadowShader.get();
            }
            graphicsPipeline_DepthMap.shader = shader;
            const Material& material = *item.material;
            graphicsPipeline_DepthMap.rasterizationState.cullMode = material.doubleSided ? CullMode::None : CullMode::Back;
            graphicsPipeline_DepthMap.rasterizationState.frontFaceDir =
                glm::determinant(glm::mat3(item.worldMatrix)) < 0.0f ? FrontFaceDir::CW : FrontFaceDir::CCW;
            context.bindPipeline(graphicsPipeline_DepthMap);
            shader->setMat4("lightSpaceMatrix", clipFromWorld);
            // 标准刚体深度着色器只在遮罩裁剪时读材质。切换后重新绑定，避免沿用上一个遮罩。
            if (standardDepth && !item.deformation && material.alphaMode != MaterialAlphaMode::Mask) {
                if (!opaqueDepthBound) {
                    shader->setInt("alphaMode", 0);
                    shader->setBool("hasDiffuseMap", false);
                    materialBindings = MaterialSystem::PassBindings{};
                    opaqueDepthBound = true;
                }
            } else {
                materialBindings.bind(context, item.material, *shader);
                opaqueDepthBound = false;
            }
            shader->setMat4("model", item.worldMatrix);
            i += drawRenderRun(context, *shader, queue.shadowCasters, i, queue.enableInstancing,
                &queue.executionStats->shadowInstancing, nullptr, &frustum) - 1;
        }
    });
    const bool ended = runRenderCommand("shadow end", [&] { context.endRendering(); });
    return context.checkErrors("shadow pass") && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
}

RenderGraphResourceHandle MeshRenderer::addCascadeShadowPass(const DirectionalShadowCascades& cascades,
    int tileWidth, int tileHeight, const std::shared_ptr<RenderQueue>& queue, RenderGraph& graph) {
    if (!depthMapShader || tileWidth > (std::numeric_limits<int>::max)() / 2 ||
        tileHeight > (std::numeric_limits<int>::max)() / 2) return {};
    if (!prepareShadowAtlas(shadowCascadeAtlas_, "shadow/directional-atlas", 2 * tileWidth, 2 * tileHeight)) return {};
    auto& framebuffer = shadowCascadeAtlas_->framebuffer();
    const auto atlas = graph.importTexture("shadow.directional-atlas", *shadowCascadeAtlas_->depthTexture());
    std::vector<ShadowAtlasTile> tiles;
    for (std::size_t index = 0; index < cascades.count; ++index)
        tiles.push_back({static_cast<std::uint32_t>(index), cascades.views[index].clipFromWorld});
    graph.addPass("directionalCascadeShadow", {RenderGraphResourceAccess::depthAttachment(atlas,
        framebuffer.depthStencilAttachment, DepthAttachmentUse::Write)},
        [this, queue, &framebuffer, tiles = std::move(tiles), tileWidth, tileHeight](RenderContext* context) {
            return renderShadowAtlas(*context, framebuffer, *queue, tiles, 2, {tileWidth, tileHeight});
        });
    return atlas;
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

MeshRenderer::LocalShadowAtlasInput MeshRenderer::addLocalShadowPass(const LocalShadowPlan& plan,
    const std::shared_ptr<RenderQueue>& queue, RenderGraph& graph) {
    if (plan.tiles.empty()) {
        localShadowAtlas_.reset();
        localShadowCache_.clear();
        return {};
    }
    if (!depthMapShader) {
        depthMapShader = assetManager_.getShaderLibrary().getPassStrict(
            ShaderHandle(ShaderLibrary::DepthOnlyShaderName()), ShaderPassType::Shadow);
        graphicsPipeline_DepthMap.shader = depthMapShader.get();
    }
    if (!depthMapShader || !prepareShadowAtlas(localShadowAtlas_, "shadow/local-atlas", plan.stats.atlasExtent.x,
        plan.stats.atlasExtent.y)) {
        localShadowCache_.clear();
        return {};
    }
    const auto programRevision = assetManager_.getShaderLibrary().standardShadowRevision(*depthMapShader);
    const bool preserve = localShadowCache_.canPreserve(plan.tileResolution, plan.tilesPerRow, programRevision);
    if (!preserve) localShadowCache_.clear();
    std::vector<LocalShadowTileContent> refreshed;
    std::vector<ShadowAtlasTile> dirtyViews;
    for (const auto& tile : plan.tiles) {
        if (programRevision) {
            auto content = describeLocalShadowTile(tile, *queue);
            if (preserve && localShadowCache_.matches(content)) continue;
            refreshed.push_back(std::move(content));
        }
        dirtyViews.push_back(tile);
    }
    auto& framebuffer = localShadowAtlas_->framebuffer();
    const auto atlas = graph.importTexture("shadow.local-atlas", *localShadowAtlas_->depthTexture(), preserve);
    if (dirtyViews.empty()) return {atlas, 0};

    // 局部清除只覆盖待更新瓦片，其余区域延续已初始化的内容。
    auto attachment = framebuffer.depthStencilAttachment;
    if (preserve) attachment.action = AttachmentAction::Load;
    const auto count = static_cast<std::uint32_t>(dirtyViews.size());
    graph.addPass("localShadows", {RenderGraphResourceAccess::depthAttachment(atlas, attachment, DepthAttachmentUse::Write)},
        [this, queue, &framebuffer, preserve, programRevision, tiles = std::move(dirtyViews), refreshed = std::move(refreshed),
            columns = plan.tilesPerRow, resolution = plan.tileResolution](RenderContext* context) mutable {
            const auto result = renderShadowAtlas(*context, framebuffer, *queue, tiles, columns, glm::ivec2(resolution), preserve);
            if (result != RenderGraphPassResult::Success) {
                localShadowCache_.clear();
            } else if (programRevision) {
                localShadowCache_.publish(std::move(refreshed), resolution, columns, programRevision, context->recordingSubmission());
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
        if (renderShadowView(context, framebuffer, queue, tile.clipFromWorld) != RenderGraphPassResult::Success)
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
    if (!shader || !fullscreenQuad_) return false;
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

ScenePassOutput MeshRenderer::render(const RenderFrameInput& input, const CameraView& view,
    RenderGraph& rg, const RenderFrameOptions& options, float materialMipBias, const CameraView* stableView,
    FroxelTemporalHistory* fogHistory, glm::vec2 displayPixelsPerScenePixel) {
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
    if (!hasValidTarget()) return {};
    // 前向 PBR 阶段使用场景数据、材质数据和共享的 MeshResource 提交绘制。
    updateEnvironment(input.environmentHdrPath);
    auto renderQueue = std::make_shared<RenderQueue>();
    // 只借用上一视图的数量估算容量。资源、可见性和顺序均由本次输入决定。
    const auto count = input.instances.size();
    renderQueue->opaqueItems.reserve((std::min<std::size_t>)(lastRenderStats_->opaqueItems, count));
    renderQueue->shadowCasters.reserve((std::min<std::size_t>)(lastRenderStats_->shadowItems, count));
    renderQueue->transparentItems.reserve((std::min<std::size_t>)(lastRenderStats_->transparentItems, count));
    RenderQueueBuilder().build(input, view, *renderQueue, &renderContext_);
    auto& shaders = assetManager_.getShaderLibrary();
    for (auto& caster : renderQueue->shadowCasters) {
        if (!caster.deformation) continue;
        ShaderHandle handle(ShaderLibrary::DeformedDepthShaderName());
        useDeformationDefines(handle, *caster.deformation);
        caster.deformationShadowShader = shaders.getPassStrict(handle, ShaderPassType::Shadow);
        if (caster.deformationShadowShader)
            caster.deformationShadowRevision = shaders.standardShadowRevision(*caster.deformationShadowShader, handle);
    }
    if (!hasLoggedRenderStats_ ||
        lastRenderStats_->submittedItems != renderQueue->stats.submittedItems ||
        lastRenderStats_->visibleItems != renderQueue->stats.visibleItems ||
        lastRenderStats_->culledItems != renderQueue->stats.culledItems ||
        lastRenderStats_->transparentItems != renderQueue->stats.transparentItems) {
        Logger::Info("Render queue stats. submitted=" + std::to_string(renderQueue->stats.submittedItems) +
            ", visible=" + std::to_string(renderQueue->stats.visibleItems) +
            ", culled=" + std::to_string(renderQueue->stats.culledItems) +
            ", shadow=" + std::to_string(renderQueue->stats.shadowItems) +
            ", opaque=" + std::to_string(renderQueue->stats.opaqueItems) +
            ", transparent=" + std::to_string(renderQueue->stats.transparentItems) +
            ", triangles=" + std::to_string(renderQueue->stats.visibleTriangles));
        hasLoggedRenderStats_ = true;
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
    const auto* mainLight = input.directionalLight && input.directionalLight->isActive() ? input.directionalLight : nullptr;
    glm::mat4 lightSpaceMatrix(1.0f);
    const auto& shadowView = stableView ? *stableView : view;
    const auto shadowTarget = addShadowPass(mainLight, shadowView, renderQueue, rg, lightSpaceMatrix);
    const auto cascades = mainLight ? directionalShadowCascades(shadowView, mainLight->getDirection(),
        mainLight->shadowSettings, *renderQueue) : std::nullopt;
    if (!cascades) shadowCascadeAtlas_.reset();
    const auto shadowAtlas = cascades ? addCascadeShadowPass(*cascades, mainLight->shadowSettings.width,
        mainLight->shadowSettings.height, renderQueue, rg) : RenderGraphResourceHandle{};
    auto localLights = collectLocalLights(input);
    localLightStats_.clippedPointLights = localLights.pointCount - localLights.fixedPointCount();
    localLightStats_.clippedSpotLights = localLights.data.size() - localLights.pointCount - localLights.fixedSpotCount();
    const bool clipsFixedLights = localLightStats_.clippedPointLights || localLightStats_.clippedSpotLights;
    const bool wantsClusters = options.localLighting.mode == LocalLightingMode::Clustered ||
        (options.localLighting.mode == LocalLightingMode::Automatic && clipsFixedLights);
    std::optional<ClusterLightBuildPrograms> clusterPrograms;
    ClusteredMaterialShaders clusteredShaders;
    bool canBuildClusters = false;
    if (wantsClusters) {
        if (localLights.data.empty()) localLightStats_.fallback = LocalLightingFallback::EmptyLights;
        else if (!supportsClusteredLighting(renderContext_)) localLightStats_.fallback = LocalLightingFallback::Unsupported;
        else {
            clusterPrograms = shaders.getClusterLightBuildPrograms();
            clusteredShaders = prepareClusteredMaterialShaders(shaders, *renderQueue,
                clusterPrograms ? clusterPrograms->addressContract : std::string{});
            canBuildClusters = std::any_of(clusteredShaders.begin(), clusteredShaders.end(), [](const auto& entry) {
                return entry.second != nullptr;
            });
            if (!canBuildClusters) localLightStats_.fallback = LocalLightingFallback::ShaderUnavailable;
        }
    }
    auto& drawTarget = selectSceneTarget(options.sceneSamples);
    const bool multisampled = &drawTarget != sceneTarget_.get();
    const bool shadowDebug = mainLight && mainLight->shadowSettings.visualizeCascades;
    auto requestedFog = options.analyticFog;
    requestedFog.enabled |= options.froxelFog.enabled;
    const auto fog = resolveAnalyticFog(requestedFog, view.position.y, multisampled, shadowDebug, sceneFogStatus_);
    if (options.froxelFog.enabled && !input.fogMedia.empty() && sceneFogStatus_ == SceneFogStatus::Disabled) {
        if (multisampled) sceneFogStatus_ = SceneFogStatus::Multisampled;
        else if (shadowDebug) sceneFogStatus_ = SceneFogStatus::ShadowDebug;
    }
    const bool wantsFroxelFog = options.froxelFog.enabled &&
        (fog || (sceneFogStatus_ == SceneFogStatus::Disabled && !input.fogMedia.empty()));

    const auto compute = wantsFroxelFog ? renderContext_.computeCapabilities() : std::nullopt;
    const bool canBuildVolumeClusters = compute && std::isfinite(requestedFog.maxDistance) &&
        requestedFog.maxDistance > Camera::nearPlane && options.froxelFog.localLighting.enabled &&
        options.froxelFog.localLighting.maxLightsPerVoxel > 0 && !localLights.data.empty() &&
        compute->maxStorageBuffersPerStage >= 8 && compute->maxStorageBufferBindings >= 12 &&
        renderContext_.supportsStorageImageFormat(TextureFormat::RGBA16_Float, TextureKind::ThreeD);
    const bool wantsLocalAtlas = std::any_of(localLights.data.begin(), localLights.data.end(), [](const LocalLightData& light) {
        return light.castShadows != 0;
    });
    const auto device = wantsLocalAtlas ? renderContext_.deviceInfo() : std::nullopt;
    const auto maxShadowExtent = device ? device->maxTexture2DDimension : 2048u;
    auto localShadows = planLocalShadows(localLights, options.localShadows, maxShadowExtent, canBuildClusters);
    if (!clusterPrograms && canBuildVolumeClusters) clusterPrograms = shaders.getClusterLightBuildPrograms();
    const auto buildGrid = [&](float farDepth) -> std::shared_ptr<ClusterLightGrid> {
        return clusterPrograms ? addClusterLightPasses(renderContext_, *clusterPrograms, rg, localLights, view, targetExtent(),
            Camera::nearPlane, farDepth, options.localLighting.indexCapacity) : nullptr;
    };
    std::shared_ptr<ClusterLightGrid> grid;
    if (canBuildClusters) {
        grid = buildGrid(Camera::farPlane);
        if (grid) {
            localLightStats_.clusterDimensions = grid->dimensions;
            localLightStats_.indexCapacity = grid->indexCapacity;
        } else {
            localLightStats_.fallback = LocalLightingFallback::GridUnavailable;
            localShadows = planLocalShadows(localLights, options.localShadows, maxShadowExtent);
        }
    }
    std::shared_ptr<ClusterLightGrid> volumeGrid;
    if (canBuildVolumeClusters) {
        // 只有覆盖雾距的表面灯表才能复用。扩大的范围用独立灯表，保留表面簇边界和索引预算。
        const float fogFar = (std::max)(Camera::farPlane, requestedFog.maxDistance);
        volumeGrid = canBuildClusters && fogFar == Camera::farPlane ? grid : buildGrid(fogFar);
    }
    const auto local = addLocalShadowPass(localShadows, renderQueue, rg);
    localShadowStats_.requestedTiles = localShadows.stats.requestedTiles;
    localShadowStats_.budgetRejectedTiles = localShadows.stats.budgetRejectedTiles;
    const auto localShadowPlan = std::make_shared<const LocalShadowPlan>(std::move(localShadows));
    drawTarget.framebuffer().colorAttachments.front().clearColor = options.clearColor;
    const auto sceneTarget = rg.importTexture(multisampled ? "scene.msaa.hdr" : "scene.hdr", *drawTarget.colorTexture());
    const auto bloomMask = rg.importTexture(multisampled ? "scene.msaa.bloomMask" : "scene.bloomMask", *drawTarget.colorTexture(1));
    const auto depth = rg.importTexture("scene.depth", *drawTarget.depthTexture());
    const bool wantsAo = !multisampled && options.screenSpaceAo.enabled && std::isfinite(options.screenSpaceAo.radius) &&
        std::isfinite(options.screenSpaceAo.strength) && options.screenSpaceAo.radius > 0.f && options.screenSpaceAo.strength > 0.f &&
        supportsScreenSpaceAo(shaders, renderQueue->opaqueItems);
    SceneNormalRoughnessOutput surface;
    const bool wantsReflectionTrace = !multisampled && options.screenSpaceReflection.requestsTrace() &&
        SceneTextureHierarchy::supported(renderContext_);
    const bool wantsReflectionComposite = wantsReflectionTrace && options.screenSpaceReflection.enabled &&
        !renderQueue->opaqueItems.empty() && !(mainLight && mainLight->shadowSettings.visualizeCascades);
    if (!multisampled && (wantsAo || options.exportNormalRoughness || wantsReflectionTrace)) {
        surface = addSceneNormalRoughnessPass(rg, shaders, renderQueue, targetExtent(), view, materialMipBias, wantsAo);
    }
    ScreenSpaceAoOutput ao;
    if (wantsAo && surface.depth.isValid()) {
        if (!fullscreenQuad_) fullscreenQuad_ = createFullscreenQuad(renderContext_);
        if (fullscreenQuad_) {
            ao = addScreenSpaceAoPasses(rg, shaders, *fullscreenQuad_, surface, targetExtent(), view,
                options.screenSpaceAo);
        }
    }

    using Access = RenderGraphResourceAccess;
    std::vector<Access> lightingResources;
    if (shadowTarget.isValid()) lightingResources.push_back(Access::sampleIfWritten(shadowTarget));
    if (shadowAtlas.isValid()) lightingResources.push_back(Access::sampleIfWritten(shadowAtlas));
    if (local.handle.isValid()) {
        lightingResources.push_back(local.tilesToRender ? Access::sampleIfWritten(local.handle) :
            Access::sampleIfAvailable(local.handle));
    }
    if (grid) {
        lightingResources.push_back(Access::readFragmentStorageIfAvailable(grid->parameters.handle, grid->parameters.range(), true));
        lightingResources.push_back(Access::readFragmentStorageIfAvailable(grid->lights.handle, grid->lights.range(), true));
        lightingResources.push_back(Access::readFragmentStorageIfAvailable(grid->spans.handle, grid->spans.range()));
        lightingResources.push_back(Access::readFragmentStorageIfAvailable(grid->indices.handle, grid->indices.range()));
    }
    const auto weighted = multisampled || (mainLight && mainLight->shadowSettings.visualizeCascades) ? nullptr :
        prepareWeightedMaterialPlan(renderContext_, shaders, *renderQueue, clusteredShaders, grid.get());
    float maxToonWidth = 0.f;
    if (!multisampled && !shadowDebug) {
        for (const auto& item : renderQueue->opaqueItems) {
            if (item.material->shadingModel == ShadingModel::Toon && item.material->toonOutlineWidth > 0.f)
                maxToonWidth = std::max(maxToonWidth, std::min(item.material->toonOutlineWidth, Material::maxToonOutlineWidth));
        }
    }
    if (maxToonWidth > 0.f && !fullscreenQuad_) fullscreenQuad_ = createFullscreenQuad(renderContext_);
    const auto toonCapture = maxToonWidth > 0.f && fullscreenQuad_
        ? createToonOutlineCapture(rg, renderContext_, targetExtent()) : RenderGraphFramebufferViews{};
    const bool wantsToonOutline = !toonCapture.colors.empty();

    enum class ForwardQueue { Opaque, Transparent, Both, Weighted };
    auto drawForward = [this, view, renderQueue, mainLight, lightSpaceMatrix, shadowTarget, shadowAtlas, cascades, local,
        timeSeconds = std::isfinite(options.time) ? options.time : 0.f, style = options.sceneStyle,
        localLights = std::move(localLights), localShadows = localShadowPlan, grid,
        clusteredShaders = std::move(clusteredShaders), materialMipBias, ao, weighted](RenderContext* renderContext,
            const RenderGraphPassInputs& inputs, FrameBufferInfo& target, ForwardQueue queue, RenderGraphResourceHandle transmission,
            const TransparentFogInputs& fogInputs) {
        if (!renderContext->beginRendering(target)) return RenderGraphPassResult::Skipped;
        const auto* shadowDepth = inputs.sampledTexture(shadowTarget);
        const auto* cascadeAtlas = inputs.sampledTexture(shadowAtlas);
        const auto* cascadePlan = cascades ? &*cascades : nullptr;
        const auto* localAtlas = inputs.sampledTexture(local.handle);
        if (localAtlas) {
            localShadowStats_.atlasExtent = localShadows->stats.atlasExtent;
            localShadowStats_.renderedTiles = local.tilesToRender;
            localShadowStats_.reusedTiles = static_cast<std::uint32_t>(localShadows->tiles.size()) - local.tilesToRender;
        }
        const ClusteredMaterialShaders* activeClusters = nullptr;
        const bool weightedPass = queue == ForwardQueue::Weighted;
        const auto& clusterPrograms = weightedPass ? weighted->clustered : clusteredShaders;
        if (grid && !clusterPrograms.empty()) {
            if (bindClusteredLights(*renderContext, *grid, inputs, clusterPrograms)) activeClusters = &clusterPrograms;
            else {
                auto& stats = weightedPass ? weighted->recordedLights : localLightStats_;
                stats.fallback = LocalLightingFallback::BindingUnavailable;
            }
        }

        const auto fogBindings = prepareTransparentFog(inputs, fogInputs, view, sceneFogStatus_, froxelFogStats_);
        const auto* addresses = grid ? &grid->addressContract : nullptr;
        if (weightedPass) {
            constexpr auto name = "scene weighted material draws";
            const bool drawn = runRenderCommand(name, [&] {
                renderContext->setDepthStencilState({true, false});
                renderItemsWithMaterials(renderContext, assetManager_, view, mainLight, lightSpaceMatrix,
                    graphicsPipeline, defaultLitShader, iblSystem_.get(), weighted->weightedItems, shadowDepth, cascadeAtlas,
                    cascadePlan, localLights, *localShadows, localAtlas, materialMipBias, false,
                    {nullptr, &fogBindings, addresses, &weighted->fogDraws, false, timeSeconds, style},
                    activeClusters, weighted->recordedLights, &weighted->fixed);
            });
            const bool ended = runRenderCommand(name, [&] { renderContext->endRendering(); });
            return renderContext->checkErrors(name) && drawn && ended ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        }
        const auto drawItems = [&](const std::vector<RenderItem>& items, bool writeDepth, bool useAo, const Texture2D* background) {
            renderContext->setDepthStencilState({true, writeDepth});
            transparentTransmissionDraws_ += renderItemsWithMaterials(renderContext, assetManager_, view, mainLight, lightSpaceMatrix,
                graphicsPipeline, defaultLitShader, iblSystem_.get(), items, shadowDepth, cascadeAtlas,
                cascadePlan, localLights, *localShadows, localAtlas, materialMipBias, useAo,
                {background, writeDepth ? nullptr : &fogBindings, addresses, &transparentFogDraws_,
                    writeDepth && target.colorAttachments.size() == 4, timeSeconds, style}, activeClusters, localLightStats_, nullptr,
                writeDepth ? renderQueue.get() : nullptr);
        };
        if (queue != ForwardQueue::Transparent) {
            const auto* occlusion = inputs.sampledTexture(ao.full);
            if (occlusion) {
                runRenderCommand("Apply screen-space AO", [&] {
                    ambientOcclusionApplied_ = renderContext->bindPassTexture2D(screenSpaceInputSlot, *occlusion);
                });
            }
            drawItems(renderQueue->opaqueItems, true, ambientOcclusionApplied_, nullptr);
        }
        // 透明队列沿用从远到近的顺序，只测试不透明深度。
        if (queue != ForwardQueue::Opaque && !renderQueue->transparentItems.empty()) {
            const auto& sorted = weightedTransparencyDraws_ ? weighted->sortedItems : renderQueue->transparentItems;
            drawItems(sorted, false, false, inputs.sampledTexture(transmission));
            renderContext->setDepthStencilState({true, true});
        }
        if (localLightStats_.clusteredDraws) localLightStats_.applied = LocalLightingMode::Clustered;
        if (localLightStats_.fixedDraws || !localLightStats_.clusteredDraws) {
            localLightStats_.clippedPointLights = localLights.pointCount - localLights.fixedPointCount();
            localLightStats_.clippedSpotLights = localLights.data.size() - localLights.pointCount - localLights.fixedSpotCount();
        } else {
            localLightStats_.clippedPointLights = 0;
            localLightStats_.clippedSpotLights = 0;
        }

        renderContext->endRendering();
        return renderContext->checkErrors("scene pass") ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
    };
    const auto forward = std::make_shared<decltype(drawForward)>(std::move(drawForward));
    const auto addForwardPass = [&](const char* name, FrameBufferInfo& target, ForwardQueue queue,
        RenderGraphResourceHandle transmission = {}, TransparentFogInputs fogInputs = {}) {
        auto resources = lightingResources;
        resources.push_back(Access::colorAttachment(sceneTarget, target.colorAttachments[0]));
        resources.push_back(Access::colorAttachment(bloomMask, target.colorAttachments[1]));
        resources.push_back(Access::depthAttachment(depth, target.depthStencilAttachment,
            queue == ForwardQueue::Transparent ? DepthAttachmentUse::TestOnly : DepthAttachmentUse::Write));
        if (ao.full.isValid() && queue != ForwardQueue::Transparent) resources.push_back(Access::sampleIfWritten(ao.full));
        if (transmission.isValid()) resources.push_back(Access::sampleIfWritten(transmission));
        declareTransparentFogInputs(resources, fogInputs);
        const auto capture = queue != ForwardQueue::Transparent ? toonCapture : RenderGraphFramebufferViews{};
        for (const auto color : capture.colors) resources.emplace_back(color, TextureAccess::ColorAttachment);
        return rg.addPass(name, std::move(resources),
            [forward, &rg, &target, queue, transmission, capture, fogInputs = std::move(fogInputs)](RenderContext* context,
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
                        return (*forward)(context, inputs, combined, queue, transmission, fogInputs);
                    }
                }
                return (*forward)(context, inputs, target, queue, transmission, fogInputs);
            });
    };
    const bool captureOpaque = !multisampled && (options.exportOpaqueColor || (wantsReflectionTrace && surface.normalRoughness.isValid()));
    const bool wantsTransmission = !multisampled && std::any_of(renderQueue->transparentItems.begin(),
        renderQueue->transparentItems.end(), [](const RenderItem& item) {
            return item.material && item.material->hasTransmission() && item.shader().name == ShaderLibrary::DefaultLitShaderName();
        });
    const bool splitTransparency = (captureOpaque || ao.full.isValid() || wantsTransmission || weighted || fog ||
        wantsFroxelFog || wantsToonOutline) && !renderQueue->transparentItems.empty();
    auto& framebuffer = drawTarget.framebuffer();
    const auto scenePass = addForwardPass(splitTransparency ? "sceneOpaque" : "scenePass", framebuffer,
        splitTransparency ? ForwardQueue::Opaque : ForwardQueue::Both);
    const auto opaqueColor = captureOpaque ? addOpaqueColorSnapshot(rg, sceneTarget, scenePass, drawTarget)
        : RenderGraphResourceHandle{};
    RenderGraphResourceHandle hierarchy;
    if (!multisampled && (options.exportDepthHierarchy || (wantsReflectionTrace && opaqueColor.isValid()))) {
        if (!sceneDepthHierarchy_)
            sceneDepthHierarchy_ = std::make_unique<SceneTextureHierarchy>(SceneTextureHierarchy::Kind::ViewDepth);
        hierarchy = sceneDepthHierarchy_->addPasses(rg, renderContext_, shaders, depth, view.projection);
    } else {
        sceneDepthHierarchy_.reset();
    }
    RenderGraphResourceHandle trace, reflectedOpaque;
    std::shared_ptr<const ScreenSpaceReflectionMeasurement> reflectionMeasurement;
    if (wantsReflectionTrace && opaqueColor.isValid() && hierarchy.isValid()) {
        if (!screenSpaceReflection_) screenSpaceReflection_ = std::make_unique<ScreenSpaceReflection>();
        trace = screenSpaceReflection_->addTrace(rg, renderContext_, shaders, opaqueColor, hierarchy,
            surface.normalRoughness, view, options.screenSpaceReflection);
        if (options.screenSpaceReflection.measureTrace)
            reflectionMeasurement = screenSpaceReflection_->addMeasurement(rg, renderContext_, shaders, trace, hierarchy,
                surface.normalRoughness, view, options.screenSpaceReflection);
        if (wantsReflectionComposite && trace.isValid()) {
            const auto terms = addSceneReflectionTermsPass(rg, shaders, renderQueue, targetExtent(), view, materialMipBias, iblSystem_.get());
            reflectedOpaque = screenSpaceReflection_->addComposite(rg, shaders, opaqueColor, trace, terms);
            // 帧图只将完整的候选颜色写回主附件。合成失败时透明仍载入原不透明颜色。
            if (reflectedOpaque.isValid() && !addOpaqueReflectionCopy(rg, reflectedOpaque, sceneTarget, framebuffer.colorAttachments[0]))
                reflectedOpaque = {};
        }
    } else {
        screenSpaceReflection_.reset();
    }
    // 屏幕空间反射和折射背景都取原不透明辐亮度，雾随后合成到主颜色和自发光遮罩。
    if (wantsToonOutline) {
        if (toonOutlineFramebuffer_.colorAttachments.empty()) {
            toonOutlineFramebuffer_.colorAttachments = {framebuffer.colorAttachments.front()};
            toonOutlineFramebuffer_.colorAttachments.front().action = AttachmentAction::Load;
        }
        addToonOutline(rg, shaders, *fullscreenQuad_, toonCapture, view, displayPixelsPerScenePixel,
            maxToonWidth, sceneTarget, depth, toonOutlineFramebuffer_);
    }
    RenderGraphResourceHandle transmission;
    if (wantsTransmission) {
        if (!fullscreenQuad_) fullscreenQuad_ = createFullscreenQuad(renderContext_);
        if (fullscreenQuad_) transmission = addTransmissionInput(rg, shaders, *fullscreenQuad_, sceneTarget, depth, view);
    }
    FroxelFogGrid fogGrid;
    if (!options.froxelFog.enabled) froxelFog_.reset();
    if (froxelFog_) froxelFog_->trimImagesToBudget(options.froxelFog.imageBudgetBytes);
    if (wantsFroxelFog) {
        if (!froxelFog_) froxelFog_ = std::make_unique<FroxelFog>();
        fogGrid = froxelFog_->schedule(rg, renderContext_, shaders, view, targetExtent(), fog ? &*fog : nullptr,
            requestedFog.maxDistance, options.time, input.fogMedia, options.froxelFog,
            {mainLight, shadowTarget, shadowAtlas, lightSpaceMatrix, cascades ? &*cascades : nullptr},
            volumeGrid, {local.handle, localShadowPlan.get(), local.tilesToRender != 0}, fogHistory, froxelFogStats_);
    }
    RenderGraphResourceHandle fogDebug;
    if (fog || fogGrid.composite) {
        if (!fullscreenQuad_) fullscreenQuad_ = createFullscreenQuad(renderContext_);
        if (fullscreenQuad_) {
            if (fogFramebuffer_.colorAttachments.empty()) {
                fogFramebuffer_.colorAttachments = framebuffer.colorAttachments;
                for (auto& attachment : fogFramebuffer_.colorAttachments) attachment.action = AttachmentAction::Load;
            }
            addSceneFogPass(rg, shaders, *fullscreenQuad_, fogFramebuffer_, sceneTarget, bloomMask, depth, view, fog, fogGrid,
                sceneFogStatus_, froxelFogStats_);
            fogDebug = addFroxelDebugSlice(rg, shaders, *fullscreenQuad_, fogGrid, options.froxelFog.debugView,
                options.froxelFog.debugSlice, froxelFogStats_);
        }
    }
    if (splitTransparency) {
        const TransparentFogInputs fogInputs{fog, fogGrid, targetExtent()};
        if (transparentFramebuffer_.colorAttachments.empty()) {
            transparentFramebuffer_.colorAttachments = framebuffer.colorAttachments;
            for (auto& attachment : transparentFramebuffer_.colorAttachments) attachment.action = AttachmentAction::Load;
            transparentFramebuffer_.depthStencilAttachment = framebuffer.depthStencilAttachment;
            transparentFramebuffer_.depthStencilAttachment.action = AttachmentAction::Load;
        }
        if (weighted) {
            if (!fullscreenQuad_) fullscreenQuad_ = createFullscreenQuad(renderContext_);
            auto weightedInputs = lightingResources;
            declareTransparentFogInputs(weightedInputs, fogInputs);
            if (fullscreenQuad_) addWeightedTransparency(rg, shaders, *fullscreenQuad_, sceneTarget, bloomMask, depth,
                transparentFramebuffer_, std::move(weightedInputs),
                [forward, fogInputs](RenderContext* context, const RenderGraphPassInputs& inputs, FrameBufferInfo& target) {
                    return (*forward)(context, inputs, target, ForwardQueue::Weighted, {}, fogInputs);
                },
                [this, weighted] {
                    weightedTransparencyDraws_ = static_cast<std::uint32_t>(weighted->weightedItems.size());
                    transparentFogDraws_ += weighted->fogDraws;
                    localLightStats_.fixedDraws += weighted->recordedLights.fixedDraws;
                    localLightStats_.clusteredDraws += weighted->recordedLights.clusteredDraws;
                    if (weighted->recordedLights.fallback != LocalLightingFallback::None)
                        localLightStats_.fallback = weighted->recordedLights.fallback;
                });
        }
        addForwardPass("sceneTransparent", transparentFramebuffer_, ForwardQueue::Transparent, transmission, fogInputs);
    }
    if (options.debugLightMarkers && (mainLight || !input.pointLights.empty() || !input.spotLights.empty())) {
        addLightDebugPass(input, view, rg, drawTarget, sceneTarget, depth);
    }
    if (!multisampled) {
        const bool exportSurface = options.needsSceneVelocity() || options.usesShutterBlur();
        return {sceneTarget, {}, bloomMask, depth, exportSurface ? renderQueue : nullptr, grid, opaqueColor,
            surface.normalRoughness, ao.full, ao.half, ao.algorithm, hierarchy, trace, reflectedOpaque, reflectionMeasurement,
            fogGrid.integrated, fogDebug};
    }

    const auto resolvedHdr = rg.importTexture("scene.hdr", *sceneTarget_->colorTexture());
    const auto resolvedBloom = rg.importTexture("scene.bloomMask", *sceneTarget_->colorTexture(1));
    RenderGraphResourceAccess maskSource(bloomMask, TextureAccess::ResolveSource);
    maskSource.producer = scenePass;
    rg.addPass("sceneResolve",
        {{sceneTarget, TextureAccess::ResolveSource}, maskSource,
            {resolvedHdr, TextureAccess::ResolveDestination}, {resolvedBloom, TextureAccess::ResolveDestination}},
        [this, &drawTarget](RenderContext* context) {
            return context->resolveColors(drawTarget.framebuffer(), sceneTarget_->framebuffer())
                ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    return {resolvedHdr, sceneTarget, resolvedBloom, {}, nullptr, grid, {}, {}, {}, {}};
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
            DepthStencilState depth;
            depth.depthTest = true;
            depth.depthWrite = false;
            context->setDepthStencilState(depth);

            GraphicsPipeline pipeline;
            pipeline.shader = lightDebugShader.get();
            context->bindPipeline(pipeline);
            auto& shader = *lightDebugShader;
            shader.use();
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
            context->endRendering();
            return context->checkErrors("light debug pass") ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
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
