#include "MeshRenderer.h"
#include <RHI/Shader.h>
#include "Base/Camera.h"
#include "Base/Light.h"
#include "RenderGraph/RenderGraph.h"
#include "Assets/Material.h"
#include "Assets/AssetManager.h"
#include "Base/Logger.h"
#include "Renderer/MaterialSystem.h"
#include "Assets/MeshResource.h"
#include "Renderer/IBLSystem.h"
#include "Renderer/RenderTarget.h"
#include "Renderer/RenderQueueBuilder.h"
#include "RenderFrameInput.h"
#include "RenderFrameOptions.h"
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <cmath>

NAMESPACE_START

static void drawMesh(RenderContext& context, const MeshResource& mesh) {
    if (const Geometry* geometry = mesh.geometry()) {
        context.drawIndexed(*geometry, 0, static_cast<std::uint32_t>(mesh.indexCount()));
    }
}

static Shader* resolveMaterialShader(AssetManager& assetManager, const RenderItem& item, const std::shared_ptr<Shader>& fallbackShader) {
    // 材质只保存 ShaderHandle。绘制时从 ShaderLibrary 查找着色器程序，找不到时使用默认光照着色器。
    const ShaderHandle handle = MaterialSystem::resolveShaderHandle(item.materialAsset.get(),
        item.materialInstance.get(), item.supportsNormalMapping);
    if (std::shared_ptr<Shader> shader = assetManager.getShaderLibrary().get(handle))
        return shader.get();
    return fallbackShader.get();
}

static void setupLitShaderCommon(RenderContext& context, Shader& shader, const CameraView& view,
    const DirectionLight* mainLight, const std::vector<const PointLight*>& pointLights,
    const glm::mat4& lightSpaceMatrix, const IBLSystem* iblSystem) {
    // 相机、主方向光、点光源、阴影和基于图像的光照（IBL）由本渲染阶段内的绘制共享。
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

    constexpr int maxForwardPointLights = 8; // 与默认光照着色器中的点光源数组容量一致。
    int pointLightCount = 0;
    for (const PointLight* light : pointLights) {
        if (pointLightCount >= maxForwardPointLights) break;
        if (!light) continue;

        const std::string prefix = "point[" + std::to_string(pointLightCount) + "].";
        shader.setVec3((prefix + "position").c_str(), light->getPosition());
        shader.setVec3((prefix + "color").c_str(), light->getColor());
        shader.setFloat((prefix + "intensity").c_str(), light->getIntensity());
        shader.setFloat((prefix + "constant").c_str(), light->getConstantAttenuation());
        shader.setFloat((prefix + "linear").c_str(), light->getLinearAttenuation());
        shader.setFloat((prefix + "quadratic").c_str(), light->getQuadraticAttenuation());
        shader.setFloat((prefix + "range").c_str(), light->getRange());
        pointLightCount++;
    }
    shader.setInt("pointLightCount", pointLightCount);
}

static void renderItemsWithMaterials(RenderContext* renderContext, AssetManager& assetManager,
    const CameraView& view, const DirectionLight* mainLight, const std::vector<const PointLight*>& pointLights,
    const glm::mat4& lightSpaceMatrix,
    GraphicsPipeline basePipeline, const std::shared_ptr<Shader>& fallbackShader, const IBLSystem* iblSystem,
    const std::vector<RenderItem>& items, const Texture2D* shadowDepth) {
    // RenderQueue 已按着色器、材质和网格排序。连续使用同一着色器时，可复用本阶段的公共状态。
    Shader* boundShader = nullptr;
    for (const RenderItem& item : items) {
        if (!item.meshResource || !item.material) {
            continue;
        }

        Shader* shader = resolveMaterialShader(assetManager, item, fallbackShader);
        if (!shader) continue;
        if (boundShader != shader) {
            basePipeline.shader = shader;
            renderContext->bindPipeline(basePipeline);
            setupLitShaderCommon(*renderContext, *shader, view, mainLight, pointLights, lightSpaceMatrix, iblSystem);
            renderContext->bindTexture2D(1, shadowDepth);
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
            blend.blendState.enabled = material.isTransparent();
            blend.blendState.srcColor = BlendFactor::SrcAlpha;
            basePipeline.rasterizationState.blendState.attachmentsBlendState.push_back(blend);
        }
        renderContext->bindPipeline(basePipeline);
        MaterialSystem::bindResolvedMaterial(*renderContext, item.materialAsset.get(), item.materialInstance.get(), *shader, 2);
        shader->setBool("hasNormalMap", material.hasNormalMap() && item.supportsNormalMapping);
        ShaderObjectParameters object;
        object.model = item.worldMatrix;
        object.receiveShadows = item.receiveShadows && shadowDepth;
        shader->bindObjectParameters(object);
        drawMesh(*renderContext, *item.meshResource);
    }
}
static RenderTargetDesc sceneTargetDescription(int width, int height) {
    SamplerInfo depthSampler;
    depthSampler.minFilter = depthSampler.magFilter = TexelFilter::Nearest;
    depthSampler.addressMode = SamplerAddressMode::ClampToEdge;
    RenderTargetDesc sceneTargetDesc;
    sceneTargetDesc.debugName = "scene/hdr";
    sceneTargetDesc.width = width;
    sceneTargetDesc.height = height;
    RenderTargetColorDesc sceneColor;
    sceneColor.format = TextureFormat::RGBA32_Float;
    sceneColor.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    sceneColor.clearColor = glm::vec4(0.1f, 0.05f, 0.15f, 1.0f);
    sceneColor.resolveDestination = true;
    sceneTargetDesc.colors.emplace_back(sceneColor);
    // 泛光单独读取材质自发光遮罩。
    RenderTargetColorDesc bloomMask;
    bloomMask.format = TextureFormat::RGBA32_Float;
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
    depthStencilState.depthTest = true;
    depthStencilState.depthWrite = true;
    depthMapShader = assetManager_.getShaderLibrary().getPassStrict(
        ShaderHandle(ShaderLibrary::DepthOnlyShaderName()), ShaderPassType::Shadow);
    defaultLitShader = assetManager_.getShaderLibrary().getPass(
        ShaderHandle(ShaderLibrary::DefaultLitShaderName()), ShaderPassType::Forward);
    if (renderContext_.windowsWidth > 0 && renderContext_.windowsHeight > 0) {
        resize(renderContext_.windowsWidth, renderContext_.windowsHeight);
    }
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

std::size_t MeshRenderer::sceneAttachmentBytes() const {
    if (!hasValidTarget()) return 0;
    const auto resolvedBytes = EstimateRenderTargetBytes(sceneTarget_->desc());
    return resolvedBytes + (multisampleTarget_ ? EstimateRenderTargetBytes(multisampleTarget_->desc()) : 0);
}

bool MeshRenderer::resize(int width, int height) {
    if (width <= 0 || height <= 0) return false;
    if (hasValidTarget() && sceneTarget_->width() == width && sceneTarget_->height() == height) return true;
    // 替换附件之前，先释放引用它们的调试视图。
    lightDebugFramebuffer_ = {};
    if (!sceneTarget_) {
        sceneTarget_ = std::make_unique<RenderTarget>(renderContext_, sceneTargetDescription(width, height));
        if (!sceneTarget_->isValid()) return false;
    } else if (!sceneTarget_->resize(width, height)) {
        return false;
    }
    multisampleTarget_.reset();
    requestedSamples_ = 1;
    sampleFallback_ = SceneSampleFallback::None;
    resolveFailed_ = false;
    return true;
}

RenderGraphResourceHandle MeshRenderer::addShadowPass(const DirectionLight* light,
    const std::shared_ptr<RenderQueue>& queue, RenderGraph& graph, glm::mat4& lightSpaceMatrix) {
    if (!light) return {};
    if (!depthMapShader) {
        depthMapShader = assetManager_.getShaderLibrary().getPassStrict(
            ShaderHandle(ShaderLibrary::DepthOnlyShaderName()), ShaderPassType::Shadow);
        graphicsPipeline_DepthMap.shader = depthMapShader.get();
    }
    if (!depthMapShader) return {};

    const auto& settings = light->shadowSettings;
    const float directionLength = glm::length(light->getDirection());
    if (settings.width <= 0 || settings.height <= 0 ||
        !std::isfinite(settings.extent) || settings.extent <= 0.0f ||
        !std::isfinite(settings.nearPlane) || !std::isfinite(settings.farPlane) ||
        settings.nearPlane >= settings.farPlane || !std::isfinite(directionLength) || directionLength < 1e-6f) {
        return {};
    }

    if (!shadowTarget_) {
        RenderTargetDesc desc;
        desc.debugName = "shadow/directional";
        desc.width = settings.width;
        desc.height = settings.height;
        desc.depth.enabled = true;
        desc.depth.format = TextureFormat::D24_UNorm;
        desc.depth.useStencil = false;
        // 阴影贴图边缘按无遮挡处理。
        desc.depth.sampler.addressMode = SamplerAddressMode::ClampToBorder;
        shadowTarget_.reset(new RenderTarget(renderContext_, desc));
        if (!shadowTarget_->isValid()) return {};
    }
    else if (!shadowTarget_->resize(settings.width, settings.height)) {
        return {};
    }

    const auto direction = light->getDirection() / directionLength;
    const glm::vec3 up = std::abs(direction.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(0, 0, 1);
    const auto projection = glm::ortho(-settings.extent, settings.extent, -settings.extent, settings.extent,
        settings.nearPlane, settings.farPlane);
    lightSpaceMatrix = projection * glm::lookAt(-40.0f * direction, glm::vec3(0), up);

    const auto shadowTarget = graph.importTexture("shadow.depth", *shadowTarget_->depthTexture());
    graph.addPass("shadowPass", {RenderGraphResourceAccess::depthAttachment(shadowTarget,
        shadowTarget_->framebuffer().depthStencilAttachment, DepthAttachmentUse::Write)},
        [this, queue, lightSpaceMatrix](RenderContext* renderContext) {
        if (!renderContext->beginRendering(shadowTarget_->framebuffer())) return RenderGraphPassResult::Skipped;
        depthStencilState.depthTest = true;
        depthStencilState.depthWrite = true;
        // 绘制阴影深度图时施加深度偏移，防止接收面产生自身阴影。
        graphicsPipeline_DepthMap.rasterizationState.depthBiasSlope = 2.0f;
        graphicsPipeline_DepthMap.rasterizationState.depthBiasConstant = 4.0f;

        renderContext->setDepthStencilState(depthStencilState);
        graphicsPipeline_DepthMap.rasterizationState.cullMode = CullMode::Back;
        graphicsPipeline_DepthMap.rasterizationState.frontFaceDir = FrontFaceDir::CCW;
        renderContext->bindPipeline(graphicsPipeline_DepthMap);
        depthMapShader->setMat4("lightSpaceMatrix", lightSpaceMatrix);
        for (const RenderItem& item : queue->shadowCasters) {
            if (!item.meshResource || !item.material) {
                continue;
            }
            const Material& material = *item.material;
            graphicsPipeline_DepthMap.rasterizationState.cullMode = material.doubleSided ? CullMode::None : CullMode::Back;
            graphicsPipeline_DepthMap.rasterizationState.frontFaceDir = glm::determinant(glm::mat3(item.worldMatrix)) < 0.0f ? FrontFaceDir::CW : FrontFaceDir::CCW;
            renderContext->bindPipeline(graphicsPipeline_DepthMap);
            MaterialSystem::bindResolvedMaterial(*renderContext, item.materialAsset.get(), item.materialInstance.get(), *depthMapShader, 2);
            depthMapShader->setMat4("model", item.worldMatrix);
            drawMesh(*renderContext, *item.meshResource);
        }
        renderContext->endRendering();

        return renderContext->checkErrors("shadow pass") ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    return shadowTarget;
}

void MeshRenderer::updateEnvironment(const std::string& hdrPath) {
    const auto resolvedPath = hdrPath.empty() ? std::string{} : assetManager_.resolvePath(hdrPath);
    auto& shaders = assetManager_.getShaderLibrary();
    const auto reloads = shaders.getStats().successfulReloads;
    if (resolvedPath == environmentPath_ && (!environmentNeedsShaders_ || reloads == environmentShaderReloads_)) {
        return;
    }

    environmentPath_ = resolvedPath;
    environmentShaderReloads_ = reloads;
    environmentNeedsShaders_ = false;
    if (resolvedPath.empty()) {
        iblSystem_.reset();
        return;
    }

    std::unique_ptr<IBLSystem> candidate(new IBLSystem(renderContext_));
    if (candidate->initialize(resolvedPath, assetManager_)) {
        iblSystem_ = std::move(candidate);
    }
    else {
        environmentNeedsShaders_ = candidate->needsShaders();
        iblSystem_.reset();
        Logger::Warn("Scene environment lighting disabled. hdr=" + resolvedPath);
    }
}

ScenePassOutput MeshRenderer::render(const RenderFrameInput& input, const CameraView& view,
    RenderGraph& rg, const RenderFrameOptions& options) {
    if (!hasValidTarget()) return {};
    // 前向 PBR 阶段使用场景数据、材质数据和共享的 MeshResource 提交绘制。
    updateEnvironment(input.environmentHdrPath);
    std::shared_ptr<RenderQueue> renderQueue(new RenderQueue());
    RenderQueueBuilder().build(input, view, *renderQueue);
    if (!hasLoggedRenderStats_ ||
        lastRenderStats_.submittedItems != renderQueue->stats.submittedItems ||
        lastRenderStats_.visibleItems != renderQueue->stats.visibleItems ||
        lastRenderStats_.culledItems != renderQueue->stats.culledItems ||
        lastRenderStats_.transparentItems != renderQueue->stats.transparentItems) {
        Logger::Info("Render queue stats. submitted=" + std::to_string(renderQueue->stats.submittedItems) +
            ", visible=" + std::to_string(renderQueue->stats.visibleItems) +
            ", culled=" + std::to_string(renderQueue->stats.culledItems) +
            ", shadow=" + std::to_string(renderQueue->stats.shadowItems) +
            ", opaque=" + std::to_string(renderQueue->stats.opaqueItems) +
            ", transparent=" + std::to_string(renderQueue->stats.transparentItems) +
            ", triangles=" + std::to_string(renderQueue->stats.visibleTriangles));
        hasLoggedRenderStats_ = true;
    }
    lastRenderStats_ = renderQueue->stats;
    const auto* mainLight = input.directionalLight;
    glm::mat4 lightSpaceMatrix(1.0f);
    const auto shadowTarget = addShadowPass(mainLight, renderQueue, rg, lightSpaceMatrix);
    auto& drawTarget = selectSceneTarget(options.sceneSamples);
    const bool multisampled = &drawTarget != sceneTarget_.get();
    drawTarget.framebuffer().colorAttachments.front().clearColor = options.clearColor;
    const auto sceneTarget = rg.importTexture(multisampled ? "scene.msaa.hdr" : "scene.hdr", *drawTarget.colorTexture());
    const auto bloomMask = rg.importTexture(multisampled ? "scene.msaa.bloomMask" : "scene.bloomMask", *drawTarget.colorTexture(1));
    const auto depth = rg.importTexture("scene.depth", *drawTarget.depthTexture());

    const auto& framebuffer = drawTarget.framebuffer();
    std::vector<RenderGraphResourceAccess> sceneResources = {
        RenderGraphResourceAccess::colorAttachment(sceneTarget, framebuffer.colorAttachments[0]),
        RenderGraphResourceAccess::colorAttachment(bloomMask, framebuffer.colorAttachments[1]),
        RenderGraphResourceAccess::depthAttachment(depth, framebuffer.depthStencilAttachment, DepthAttachmentUse::Write)
    };
    if (shadowTarget.isValid()) sceneResources.push_back(RenderGraphResourceAccess::sampleIfWritten(shadowTarget));
    const auto& pointLights = input.pointLights;
    const auto scenePass = rg.addPass("scenePass", std::move(sceneResources),
        [this, &drawTarget, view, renderQueue, mainLight, pointLights, lightSpaceMatrix,
            shadowTarget](RenderContext* renderContext, const RenderGraphPassInputs& inputs) {
        if (!renderContext->beginRendering(drawTarget.framebuffer())) return RenderGraphPassResult::Skipped;
        const auto* shadowDepth = inputs.sampledTexture(shadowTarget);

        depthStencilState.depthTest = true;
        depthStencilState.depthWrite = true;
        renderContext->setDepthStencilState(depthStencilState);
        renderItemsWithMaterials(renderContext, assetManager_, view, mainLight, pointLights, lightSpaceMatrix,
            graphicsPipeline, defaultLitShader, iblSystem_.get(), renderQueue->opaqueItems, shadowDepth);

        // 透明队列保持深度测试但关闭深度写入，并按相机距离从远到近绘制。
        if (!renderQueue->transparentItems.empty()) {
            depthStencilState.depthWrite = false;
            renderContext->setDepthStencilState(depthStencilState);
            renderItemsWithMaterials(renderContext, assetManager_, view, mainLight, pointLights, lightSpaceMatrix,
                graphicsPipeline, defaultLitShader, iblSystem_.get(), renderQueue->transparentItems, shadowDepth);
            depthStencilState.depthWrite = true;
            renderContext->setDepthStencilState(depthStencilState);
        }

        renderContext->endRendering();
        return renderContext->checkErrors("scene pass") ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    if (options.debugLightMarkers && (mainLight || !input.pointLights.empty())) {
        addLightDebugPass(input, view, rg, drawTarget, sceneTarget, depth);
    }
    if (!multisampled) {
        const bool exportSurface = options.needsSceneVelocity() || options.usesShutterBlur() || options.exportNormalRoughness;
        return {sceneTarget, {}, bloomMask, depth, exportSurface ? renderQueue : nullptr};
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
    return {resolvedHdr, sceneTarget, resolvedBloom, {}, nullptr};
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
    const auto& pointLights = input.pointLights;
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
