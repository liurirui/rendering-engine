#include "MeshRenderer.h"
#include <RHI/Shader.h>
#include "Base/Camera.h"
#include "Base/Light.h"
#include "RenderGraph/RenderGraph.h"
#include "Base/Material.h"
#include "Base/AssetManager.h"
#include "Base/Logger.h"
#include "Renderer/MaterialSystem.h"
#include "Renderer/MeshResource.h"
#include "Renderer/IBLSystem.h"
#include "Renderer/RenderTarget.h"
#include "Renderer/RenderQueueBuilder.h"
#include "Base/Scene.h"
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glad.h>
#include <cmath>

NAMESPACE_START

static Shader* resolveMaterialShader(AssetManager& assetManager, const RenderItem& item, const std::shared_ptr<Shader>& fallbackShader) {
    // 材质只保存 ShaderHandle；实际 program 从 ShaderLibrary 查找，找不到时回退默认 lit。
    const ShaderHandle handle = MaterialSystem::resolveShaderHandle(item.materialAsset.get(),
        item.materialInstance.get(), item.supportsNormalMapping);
    if (std::shared_ptr<Shader> shader = assetManager.getShaderLibrary().get(handle))
        return shader.get();
    return fallbackShader.get();
}

static void setupLitShaderCommon(Shader& shader, Scene& scene, const CameraView& view, DirectionLight* mainLight,
    const glm::mat4& lightSpaceMatrix, const IBLSystem* iblSystem) {
    // 这些是当前 pass 的共享参数：相机、主方向光、点光源、阴影和 IBL。
    shader.use();
    shader.setMat4("projection", view.projection);
    shader.setMat4("view", view.view);
    shader.setVec3("viewPos", view.position);

    shader.setMat4("lightSpaceMatrix", lightSpaceMatrix);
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
    IBLSystem::bindToShader(shader, iblSystem);

    int pointLightCount = 0;
    for (Light* lightBase : scene.GetAllLights()) {
        PointLight* light = dynamic_cast<PointLight*>(lightBase);
        if (!light || pointLightCount >= 4) {
            continue;
        }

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

static void renderItemsWithMaterials(RenderContext* renderContext, AssetManager& assetManager, Scene& scene,
    const CameraView& view, DirectionLight* mainLight, const glm::mat4& lightSpaceMatrix,
    GraphicsPipeline basePipeline, const std::shared_ptr<Shader>& fallbackShader, const IBLSystem* iblSystem,
    const std::vector<RenderItem>& items, const Texture2D* shadowDepth) {
    // RenderQueue 已按 Shader/Material/Mesh 排序，同一 Shader 连续绘制时可复用 pass 公共状态。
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
            setupLitShaderCommon(*shader, scene, view, mainLight, lightSpaceMatrix, iblSystem);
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
        shader->setBool("receiveShadows", item.receiveShadows && shadowDepth);
        MaterialSystem::bindResolvedMaterial(*renderContext, item.materialAsset.get(), item.materialInstance.get(), *shader, 2);
        shader->setBool("hasNormalMap", material.hasNormalMap() && item.supportsNormalMapping);
        shader->setMat4("model", item.worldMatrix);
        item.meshResource->draw();
    }
}
MeshRenderer::MeshRenderer(RenderContext& renderContext, AssetManager& assetManager)
    : renderContext_(renderContext), assetManager_(assetManager) {
    depthStencilState.depthTest = true;
    depthStencilState.depthWrite = true;

    //Shader
    depthMapShader = assetManager_.getShaderLibrary().getPassStrict(
        ShaderHandle(ShaderLibrary::DepthOnlyShaderName()), ShaderPassType::Shadow);
    defaultLitShader = assetManager_.getShaderLibrary().getPass(
        ShaderHandle(ShaderLibrary::DefaultLitShaderName()), ShaderPassType::Forward);
    // Main scene HDR target.
    SamplerInfo depthSampler;
    depthSampler.mipmapMode = MipmapMode::None;
    RenderTargetDesc sceneTargetDesc;
    sceneTargetDesc.debugName = "scene/hdr";
    sceneTargetDesc.width = renderContext_.windowsWidth;
    sceneTargetDesc.height = renderContext_.windowsHeight;
    RenderTargetColorDesc sceneColor;
    sceneColor.format = TextureFormat::RGBA32_Float;
    sceneColor.clearColor = glm::vec4(0.1f, 0.05f, 0.15f, 1.0f);
    sceneTargetDesc.colors.emplace_back(sceneColor);
    // Bloom reads the material emissive mask independently of the scene color.
    RenderTargetColorDesc bloomMask;
    bloomMask.format = TextureFormat::RGBA32_Float;
    bloomMask.clearColor = glm::vec4(0.0f);
    sceneTargetDesc.colors.emplace_back(bloomMask);
    sceneTargetDesc.depth.enabled = true;
    sceneTargetDesc.depth.format = TextureFormat::D24_UNorm_S8_UInt;
    sceneTargetDesc.depth.sampler = depthSampler;
    sceneTarget_.reset(new RenderTarget(renderContext_, sceneTargetDesc));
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

void MeshRenderer::setSceneClearColor(const glm::vec4& color) {
    if (!sceneTarget_ || sceneTarget_->framebuffer().colorAttachments.empty()) {
        return;
    }
    // RenderTarget 在 beginRendering 时使用 attachment.clearColor 调用 glClearBufferfv。
    sceneTarget_->framebuffer().colorAttachments[0].clearColor = color;
}

bool MeshRenderer::resize(int width, int height) {
    if (hasValidTarget() && sceneTarget_->width() == width && sceneTarget_->height() == height) return true;
    if (!sceneTarget_->resize(width, height)) return false;

    // The debug framebuffer borrows scene attachments. Rebind it on its next use.
    FrameBufferInfo oldDebug;
    lightDebugFramebuffer_.swap(oldDebug);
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
        // The edge of the shadow map is unoccluded.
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

    const auto shadowTarget = graph.importRenderTarget("shadow.depth", *shadowTarget_);
    graph.addPass("shadowPass", queue.get(), {{shadowTarget, RenderGraphAccess::Write}},
        [this, &graph, queue, lightSpaceMatrix, shadowTarget](RenderContext* renderContext) {
        if (!renderContext->beginRendering(shadowTarget_->framebuffer())) return;
        GLint previousViewport[4];
        glGetIntegerv(GL_VIEWPORT, previousViewport);
        const GLboolean polygonOffsetWasEnabled = glIsEnabled(GL_POLYGON_OFFSET_FILL);

        depthStencilState.depthTest = true;
        depthStencilState.depthWrite = true;
        glViewport(0, 0, shadowTarget_->width(), shadowTarget_->height());
        if (!polygonOffsetWasEnabled) {
            glEnable(GL_POLYGON_OFFSET_FILL);
        }
        // Offset depth-map rasterization to prevent a receiver from shadowing itself.
        glPolygonOffset(2.0f, 4.0f);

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
            item.meshResource->draw();
        }
        renderContext->endRendering();

        if (!polygonOffsetWasEnabled) {
            glDisable(GL_POLYGON_OFFSET_FILL);
        }
        glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
        graph.markWritten(shadowTarget);
        });
    return shadowTarget;
}

void MeshRenderer::updateEnvironment(const Scene& scene) {
    const auto& hdrPath = scene.getEnvironmentHdrPath();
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

    std::unique_ptr<IBLSystem> candidate(new IBLSystem());
    if (candidate->initialize(resolvedPath, shaders)) {
        iblSystem_ = std::move(candidate);
    }
    else {
        environmentNeedsShaders_ = candidate->needsShaders();
        iblSystem_.reset();
        Logger::Warn("Scene environment lighting disabled. hdr=" + resolvedPath);
    }
}

RenderGraphResourceHandle MeshRenderer::render(Scene& scene, const CameraView& view, RenderGraph& rg, bool debugLightMarkers) {
    // Forward PBR pass 将场景数据、材质数据和共享 GPU MeshResource 组合后提交绘制。
    updateEnvironment(scene);
    std::shared_ptr<RenderQueue> renderQueue(new RenderQueue());
    RenderQueueBuilder().build(scene, view, *renderQueue);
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
    auto* mainLight = scene.GetMainDirectionalLight();
    glm::mat4 lightSpaceMatrix(1.0f);
    const auto shadowTarget = addShadowPass(mainLight, renderQueue, rg, lightSpaceMatrix);
    // Scene, its debug overlay and post processing share this resource identity.
    const RenderGraphResourceHandle sceneTarget = rg.importExternal("scene.hdr", &sceneTarget_->framebuffer());

    std::vector<RenderGraphResourceAccess> sceneResources = {
        {sceneTarget, RenderGraphAccess::Write}
    };
    if (shadowTarget.isValid()) sceneResources.emplace_back(shadowTarget, RenderGraphAccess::Read);
    rg.addPass("scenePass", renderQueue.get(), std::move(sceneResources),
        [this, &rg, &scene, view, renderQueue, mainLight, lightSpaceMatrix, sceneTarget, shadowTarget](RenderContext* renderContext) {
        if (!renderContext->beginRendering(sceneTarget_->framebuffer())) return;
        const auto* shadowDepth = rg.wasWritten(shadowTarget) ? shadowTarget_->depthTexture() : nullptr;

        depthStencilState.depthTest = true;
        depthStencilState.depthWrite = true;
        const int renderWidth = sceneTarget_->width();
        const int renderHeight = sceneTarget_->height();

        glViewport(0, 0, renderWidth, renderHeight);
        renderContext->setDepthStencilState(depthStencilState);
        renderItemsWithMaterials(renderContext, assetManager_, scene, view, mainLight, lightSpaceMatrix,
            graphicsPipeline, defaultLitShader, iblSystem_.get(), renderQueue->opaqueItems, shadowDepth);

        // 透明队列保持深度测试但关闭深度写入，并按相机距离从远到近绘制。
        if (!renderQueue->transparentItems.empty()) {
            depthStencilState.depthWrite = false;
            renderContext->setDepthStencilState(depthStencilState);
            renderItemsWithMaterials(renderContext, assetManager_, scene, view, mainLight, lightSpaceMatrix,
                graphicsPipeline, defaultLitShader, iblSystem_.get(), renderQueue->transparentItems, shadowDepth);
            depthStencilState.depthWrite = true;
            renderContext->setDepthStencilState(depthStencilState);
        }

        renderContext->bindVertexArray(0);
        renderContext->endRendering();
        rg.markWritten(sceneTarget);
        });
    if (debugLightMarkers && !scene.GetAllLights().empty()) {
        addLightDebugPass(scene, view, rg, sceneTarget);
    }
    return sceneTarget;
}

void MeshRenderer::addLightDebugPass(const Scene& scene, const CameraView& view, RenderGraph& graph,
    RenderGraphResourceHandle sceneResource) {
    if (!lightDebugShader) {
        lightDebugShader = assetManager_.getShaderLibrary().getPassStrict(
            ShaderHandle(ShaderLibrary::LightDebugShaderName()), ShaderPassType::Debug);
        if (!lightDebugShader) return;
    }
    if (lightDebugFramebuffer_.colorAttachments.empty()) {
        auto& framebuffer = sceneTarget_->framebuffer();
        if (framebuffer.colorAttachments.empty() || !framebuffer.depthStencilAttachment.texture) {
            Logger::Warn("Light debug pass skipped: scene color or depth attachment unavailable.");
            return;
        }
        auto color = framebuffer.colorAttachments.front();
        color.action = AttachmentAction::None;
        lightDebugFramebuffer_.colorAttachments.push_back(color);
        lightDebugFramebuffer_.depthStencilAttachment = framebuffer.depthStencilAttachment;
        lightDebugFramebuffer_.depthStencilAttachment.action = AttachmentAction::None;
    }

    if (!lightDebugGeometryReady_) {
        cubeVBO = renderContext_.createVertexBuffer(cubeVertices, sizeof(cubeVertices));
        cubeVAO = renderContext_.createVertexArray(cubeVBO);
        renderContext_.setUpVertexBufferLayoutInfo(cubeVBO, cubeVAO, 3, 8 * sizeof(float), 0, 0);
        renderContext_.setUpVertexBufferLayoutInfo(cubeVBO, cubeVAO, 3, 8 * sizeof(float), 1, 3);
        renderContext_.setUpVertexBufferLayoutInfo(cubeVBO, cubeVAO, 2, 8 * sizeof(float), 2, 6);
        lightDebugGeometryReady_ = true;
    }

    graph.addPass("lightDebugPass", &lightDebugFramebuffer_, {{sceneResource, RenderGraphAccess::ReadWrite}},
        [this, &graph, &scene, view, sceneResource](RenderContext* context) {
            if (!graph.wasWritten(sceneResource) || !context->beginRendering(lightDebugFramebuffer_)) return;
            glViewport(0, 0, sceneTarget_->width(), sceneTarget_->height());
            DepthStencilState depth;
            depth.depthTest = true;
            depth.depthWrite = false;
            context->setDepthStencilState(depth);

            GraphicsPipeline pipeline = graphicsPipeline;
            pipeline.shader = lightDebugShader.get();
            context->bindPipeline(pipeline);
            auto& shader = *lightDebugShader;
            shader.use();
            shader.setMat4("projection", view.projection);
            shader.setMat4("view", view.view);
            shader.setFloat("lightVisualIntensity", 4.0f);
            context->bindVertexArray(cubeVAO);

            const auto drawMarker = [&](const Light& light, const glm::vec3& position, float size) {
                auto model = glm::translate(glm::mat4(1.0f), position);
                model = glm::scale(model, glm::vec3(size));
                shader.setMat4("model", model);
                shader.setVec3("lightColor", light.getColor());
                context->drawArrays(0, 36);
            };
            if (const auto* light = scene.GetMainDirectionalLight()) {
                drawMarker(*light, light->getDirection() * -80.0f, 3.0f);
            }
            for (auto* light : scene.GetAllLights()) {
                if (light->getType() == LightType::Point) {
                    auto* point = static_cast<PointLight*>(light);
                    drawMarker(*point, point->getPosition(), 0.1f);
                }
            }
            context->bindVertexArray(0);
            context->endRendering();
        });
}

bool MeshRenderer::hasValidTarget() const {
    return sceneTarget_->isValid() &&
        sceneTarget_->width() == renderContext_.windowsWidth && sceneTarget_->height() == renderContext_.windowsHeight;
}

FrameBufferInfo& MeshRenderer::getTargetFrameBuffer() {
    return sceneTarget_->framebuffer();
}

MeshRenderer::~MeshRenderer() {
    if (cubeVAO) renderContext_.deleteVertexArray(cubeVAO);
    if (cubeVBO) renderContext_.deleteVertexBuffer(cubeVBO);
}
NAMESPACE_END
