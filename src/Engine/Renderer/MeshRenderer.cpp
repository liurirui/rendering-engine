#include "MeshRenderer.h"
#include "Base/Shader.h"
#include "Base/Camera.h"
#include "Base/Light.h"
#include "RenderGraph/RenderGraph.h"
#include "Base/Material.h"
#include "Base/AssetManager.h"
#include "Base/Logger.h"
#include "Renderer/MaterialSystem.h"
#include "Renderer/IBLSystem.h"
#include "Renderer/RenderTarget.h"
#include "Renderer/RenderQueueBuilder.h"
#include "Base/Scene.h"
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glad.h>

NAMESPACE_START

static Shader* resolveMaterialShader(AssetManager& assetManager, const RenderItem& item, const std::shared_ptr<Shader>& fallbackShader) {
    // 材质只保存 ShaderHandle；实际 program 从 ShaderLibrary 查找，找不到时回退默认 lit。
    const ShaderHandle handle = MaterialSystem::resolveShaderHandle(item.materialAsset.get(),
        item.materialInstance.get(), item.mesh && item.mesh->hasTexCoords && item.mesh->hasTangents);
    if (std::shared_ptr<Shader> shader = assetManager.getShaderLibrary().get(handle))
        return shader.get();
    return fallbackShader.get();
}

static void setupLitShaderCommon(Shader& shader, Scene& scene, Camera* camera, DirectionLight* mainLight, const glm::mat4& projection, const IBLSystem* iblSystem) {
    // 这些是当前 pass 的共享参数：相机、主方向光、点光源、阴影和 IBL。
    shader.use();
    shader.setMat4("projection", projection);
    shader.setMat4("view", camera->GetViewMatrix());
    shader.setVec3("viewPos", camera->Position);

    shader.setMat4("lightSpaceMatrix", mainLight ? mainLight->LightSpaceMatrix : glm::mat4(1.0f));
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

static void renderItemsWithMaterials(RenderContext* renderContext, AssetManager& assetManager, Scene& scene, Camera* camera, DirectionLight* mainLight, const glm::mat4& projection, GraphicsPipeline basePipeline, const std::shared_ptr<Shader>& fallbackShader, const IBLSystem* iblSystem, const std::vector<RenderItem>& items, bool hasShadow) {
    // RenderQueue 已按 Shader/Material/Mesh 排序，同一 Shader 连续绘制时可复用 pass 公共状态。
    Shader* boundShader = nullptr;
    for (const RenderItem& item : items) {
        if (!item.mesh) {
            continue;
        }

        Shader* shader = resolveMaterialShader(assetManager, item, fallbackShader);
        if (!shader) continue;
        if (boundShader != shader) {
            basePipeline.shader = shader;
            renderContext->bindPipeline(basePipeline);
            setupLitShaderCommon(*shader, scene, camera, mainLight, projection, iblSystem);
            renderContext->bindTexture(hasShadow ? mainLight->getShadow()->depthMap->id : 0, 1);
            boundShader = shader;
        }

        const Material& material = item.mesh->resolvedMaterial();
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
        shader->setBool("receiveShadows", item.receiveShadows && hasShadow);
        MaterialSystem::bindResolvedMaterial(item.materialAsset.get(), item.materialInstance.get(), *shader, 2);
        shader->setBool("hasNormalMap", material.hasNormalMap() && item.mesh->hasTexCoords && item.mesh->hasTangents);
        shader->setMat4("model", item.worldMatrix);
        item.mesh->draw();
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
    sceneColor.format = TextureFormat::RGBA32F;
    sceneColor.clearColor = glm::vec4(0.1f, 0.05f, 0.15f, 1.0f);
    sceneTargetDesc.colors.emplace_back(sceneColor);
    // Bloom reads the material emissive mask independently of the scene color.
    RenderTargetColorDesc bloomMask;
    bloomMask.format = TextureFormat::RGBA32F;
    bloomMask.clearColor = glm::vec4(0.0f);
    sceneTargetDesc.colors.emplace_back(bloomMask);
    sceneTargetDesc.depth.enabled = true;
    sceneTargetDesc.depth.format = TextureFormat::Depth24_Stencil8;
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

void MeshRenderer::resize(int width, int height) {
    if (width <= 0 || height <= 0) {
        return;
    }
    if (sceneTarget_) {
        sceneTarget_->resize(width, height);
    }
}

RenderGraphResourceHandle MeshRenderer::addShadowPass(Scene& scene, const std::shared_ptr<RenderQueue>& renderQueue, RenderGraph& rg) {
    // Shadow pass 只写深度和 model/lightSpaceMatrix，不绑定完整材质贴图。
    if (!depthMapShader) {
        depthMapShader = assetManager_.getShaderLibrary().getPassStrict(
            ShaderHandle(ShaderLibrary::DepthOnlyShaderName()), ShaderPassType::Shadow);
        graphicsPipeline_DepthMap.shader = depthMapShader.get();
    }
    if (!depthMapShader || !scene.GetMainDirectionalLight()) {
        return {};
    }

    DirectionLight* light = scene.GetMainDirectionalLight();
    Shadow* shadow = light ? light->getShadow() : nullptr;
    if (!shadow) {
        Logger::Error("Shadow pass skipped: main directional light has no shadow target.");
        return {};
    }
    const RenderGraphResourceHandle shadowTarget = rg.importExternal("shadow.depth", &shadow->DepthMapFramebuffer);

    rg.addPass("shadowPass", renderQueue.get(),
        { {shadowTarget, RenderGraphAccess::Write} },
        [this, &scene, renderQueue](RenderContext* renderContext) {
        DirectionLight* light = scene.GetMainDirectionalLight();
        Shadow* shadow = light->getShadow();
        GLint previousViewport[4];
        glGetIntegerv(GL_VIEWPORT, previousViewport);
        const GLboolean polygonOffsetWasEnabled = glIsEnabled(GL_POLYGON_OFFSET_FILL);

        depthStencilState.depthTest = true;
        depthStencilState.depthWrite = true;
        renderContext->beginRendering(shadow->DepthMapFramebuffer);
        glViewport(0, 0, static_cast<GLsizei>(shadow->SHADOW_WIDTH), static_cast<GLsizei>(shadow->SHADOW_HEIGHT));
        if (!polygonOffsetWasEnabled) {
            glEnable(GL_POLYGON_OFFSET_FILL);
        }
        // Offset depth-map rasterization to prevent a receiver from shadowing itself.
        glPolygonOffset(2.0f, 4.0f);

        renderContext->setDepthStencilState(depthStencilState);
        graphicsPipeline_DepthMap.rasterizationState.cullMode = CullMode::Back;
        graphicsPipeline_DepthMap.rasterizationState.frontFaceDir = FrontFaceDir::CCW;
        renderContext->bindPipeline(graphicsPipeline_DepthMap);
        depthMapShader->setMat4("lightSpaceMatrix", light->LightSpaceMatrix);
        for (const RenderItem& item : renderQueue->shadowCasters) {
            if (!item.mesh) {
                continue;
            }
            const Material& material = item.mesh->resolvedMaterial();
            graphicsPipeline_DepthMap.rasterizationState.cullMode = material.doubleSided ? CullMode::None : CullMode::Back;
            graphicsPipeline_DepthMap.rasterizationState.frontFaceDir = glm::determinant(glm::mat3(item.worldMatrix)) < 0.0f ? FrontFaceDir::CW : FrontFaceDir::CCW;
            renderContext->bindPipeline(graphicsPipeline_DepthMap);
            MaterialSystem::bindResolvedMaterial(item.materialAsset.get(), item.materialInstance.get(), *depthMapShader, 2);
            depthMapShader->setMat4("model", item.worldMatrix);
            item.mesh->draw();
        }
        renderContext->endRendering();

        if (!polygonOffsetWasEnabled) {
            glDisable(GL_POLYGON_OFFSET_FILL);
        }
        glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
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

void MeshRenderer::render(Scene& scene, Camera* camera, RenderGraph& rg, bool debugLightMarkers) {
    // Forward PBR pass 将场景数据、材质数据和共享 GPU MeshResource 组合后提交绘制。
    const int queueWidth = renderContext_.windowsWidth;
    const int queueHeight = renderContext_.windowsHeight;
    if (!camera || queueWidth <= 0 || queueHeight <= 0) {
        return;
    }
    updateEnvironment(scene);
    const glm::mat4 queueProjection = glm::perspective(glm::radians(camera->Zoom),
        static_cast<float>(queueWidth) / static_cast<float>(queueHeight), 0.1f, 1000.0f);
    std::shared_ptr<RenderQueue> renderQueue(new RenderQueue());
    RenderQueueBuilder().build(scene, *camera, queueProjection, *renderQueue);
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
    const RenderGraphResourceHandle shadowTarget = addShadowPass(scene, renderQueue, rg);
    // Scene, its debug overlay and post processing share this resource identity.
    const RenderGraphResourceHandle sceneTarget = rg.importExternal("scene.hdr", &sceneTarget_->framebuffer());

    std::vector<RenderGraphResourceAccess> sceneResources = {
        {sceneTarget, RenderGraphAccess::Write}
    };
    if (shadowTarget.isValid()) sceneResources.emplace_back(shadowTarget, RenderGraphAccess::Read);
    rg.addPass("scenePass", renderQueue.get(), std::move(sceneResources),
        [this, &scene, camera, renderQueue, queueProjection, shadowTarget](RenderContext* renderContext) {
        DirectionLight* mainLight = scene.GetMainDirectionalLight();

        depthStencilState.depthTest = true;
        depthStencilState.depthWrite = true;
        // Update Camera UBO
        const int renderWidth = renderContext->windowsWidth;
        const int renderHeight = renderContext->windowsHeight;
        if (renderWidth <= 0 || renderHeight <= 0) {
            return;
        }
        const glm::mat4& projection = queueProjection;
        if (camera->getUBOID() == 0) {
            camera->createUBO();
        }
        camera->setProjectionMatrix(projection);
        camera->updateUBO();
        camera->bindUBO(Camera::UBO_BINDING_POINT);

        // Update Light UBO
        if (Light::uboID == 0) {
            Light::createUBO();
        }
        Light::updateUBO(scene.GetAllLights());
        Light::bindUBO();

        renderContext->beginRendering(sceneTarget_->framebuffer());
        glViewport(0, 0, renderWidth, renderHeight);
        renderContext->setDepthStencilState(depthStencilState);
        renderItemsWithMaterials(renderContext, assetManager_, scene, camera, mainLight, projection,
            graphicsPipeline, defaultLitShader, iblSystem_.get(), renderQueue->opaqueItems, shadowTarget.isValid());

        // 透明队列保持深度测试但关闭深度写入，并按相机距离从远到近绘制。
        if (!renderQueue->transparentItems.empty()) {
            depthStencilState.depthWrite = false;
            renderContext->setDepthStencilState(depthStencilState);
            renderItemsWithMaterials(renderContext, assetManager_, scene, camera, mainLight, projection,
                graphicsPipeline, defaultLitShader, iblSystem_.get(), renderQueue->transparentItems, shadowTarget.isValid());
            depthStencilState.depthWrite = true;
            renderContext->setDepthStencilState(depthStencilState);
        }

        renderContext->bindVertexArray(0);
        renderContext->endRendering();
        });
    if (debugLightMarkers && !scene.GetAllLights().empty()) {
        addLightDebugPass(scene, *camera, queueProjection, rg, sceneTarget);
    }
}

void MeshRenderer::addLightDebugPass(const Scene& scene, const Camera& camera, const glm::mat4& projection,
    RenderGraph& graph, RenderGraphResourceHandle sceneResource) {
    if (!lightDebugShader) {
        lightDebugShader = assetManager_.getShaderLibrary().getPassStrict(
            ShaderHandle(ShaderLibrary::LightDebugShaderName()), ShaderPassType::Debug);
        if (!lightDebugShader) return;
    }
    if (!lightDebugGeometryReady_) {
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

        cubeVBO = renderContext_.createVertexBuffer(cubeVertices, sizeof(cubeVertices));
        cubeVAO = renderContext_.createVertexArray(cubeVBO);
        renderContext_.setUpVertexBufferLayoutInfo(cubeVBO, cubeVAO, 3, 8 * sizeof(float), 0, 0);
        renderContext_.setUpVertexBufferLayoutInfo(cubeVBO, cubeVAO, 3, 8 * sizeof(float), 1, 3);
        renderContext_.setUpVertexBufferLayoutInfo(cubeVBO, cubeVAO, 2, 8 * sizeof(float), 2, 6);
        lightDebugGeometryReady_ = true;
    }

    graph.addPass("lightDebugPass", &lightDebugFramebuffer_, {{sceneResource, RenderGraphAccess::ReadWrite}},
        [this, &scene, &camera, projection](RenderContext* context) {
            context->beginRendering(lightDebugFramebuffer_);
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
            shader.setMat4("projection", projection);
            shader.setMat4("view", camera.GetViewMatrix());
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

FrameBufferInfo& MeshRenderer::getTargetFrameBuffer() {
    return sceneTarget_->framebuffer();
}

MeshRenderer::~MeshRenderer() {
    if (cubeVAO) renderContext_.deleteVertexArray(cubeVAO);
    if (cubeVBO) renderContext_.deleteVertexBuffer(cubeVBO);
}
NAMESPACE_END
