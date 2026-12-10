#pragma once
#include <Base/Constants.h>
#include <RHI/RenderContext.h>
#include <Renderer/RenderGraph/RenderGraphResource.h>
#include <Renderer/RenderFrameOptions.h>
#include <memory>
#include "Renderer/RenderQueue.h"
class RenderGraph;

NAMESPACE_START

class AssetManager;
struct CameraView;
class DirectionLight;
class Shader;
class Texture2D;
struct RenderFrameInput;
class IBLSystem;
class RenderTarget;

struct ScenePassOutput {
    RenderGraphResourceHandle hdr;
    RenderGraphResourceHandle multisampledHdr;
    RenderGraphResourceHandle emissiveMask; // Single-sampled, like hdr, including after resolve.
};

class MeshRenderer {
public:
    MeshRenderer(RenderContext& renderContext, AssetManager& assetManager);
    ~MeshRenderer();
    ScenePassOutput render(const RenderFrameInput& input, const CameraView& view, RenderGraph& rg,
        const RenderFrameOptions& options);
    void handleUnwrittenScene(const RenderGraph& graph, const ScenePassOutput& output);
    bool resize(int width, int height);
    bool hasValidTarget() const;
    glm::ivec2 targetExtent() const;
    std::uint32_t sceneSamples() const;
    SceneSampleFallback sceneSampleFallback() const { return sampleFallback_; }
    std::size_t sceneAttachmentBytes() const;
    const RenderStats& getRenderStats() const { return lastRenderStats_; }

private:
    RenderGraphResourceHandle addShadowPass(const DirectionLight* light, const std::shared_ptr<RenderQueue>& queue,
        RenderGraph& graph, glm::mat4& lightSpaceMatrix);

    //shader
    RenderContext& renderContext_;
    AssetManager& assetManager_;
    std::shared_ptr<Shader> defaultLitShader;
    std::shared_ptr<Shader> depthMapShader;

    // Main HDR scene target. Attachment ownership and resizing are centralized here.
    std::unique_ptr<RenderTarget> sceneTarget_;
    std::unique_ptr<RenderTarget> multisampleTarget_;
    std::uint32_t requestedSamples_ = 1;
    SceneSampleFallback sampleFallback_ = SceneSampleFallback::None;
    bool resolveFailed_ = false;
    RenderTarget& selectSceneTarget(std::uint32_t requestedSamples);
    std::unique_ptr<RenderTarget> shadowTarget_;
    FrameBufferInfo lightDebugFramebuffer_;
    std::shared_ptr<Shader> lightDebugShader;
    std::unique_ptr<Geometry> lightDebugGeometry_;
    void addLightDebugPass(const RenderFrameInput& input, const CameraView& view, RenderGraph& graph,
        RenderTarget& colorTarget, RenderGraphResourceHandle sceneResource, RenderGraphResourceHandle sceneDepth);

    void updateEnvironment(const std::string& hdrPath);
    std::string environmentPath_;
    std::unique_ptr<IBLSystem> iblSystem_;
    bool environmentNeedsShaders_ = false;
    size_t environmentShaderReloads_ = 0;
    RenderStats lastRenderStats_;
    bool hasLoggedRenderStats_ = false;

  

    //Render pipeline status
    GraphicsPipeline graphicsPipeline, graphicsPipeline_DepthMap;
    DepthStencilState depthStencilState;

    //cube
    float cubeVertices[288] = {
        // back face
        -1.0f, -1.0f, -1.0f,  0.0f,  0.0f, -1.0f, 0.0f, 0.0f, // bottom-left
         1.0f,  1.0f, -1.0f,  0.0f,  0.0f, -1.0f, 1.0f, 1.0f, // top-right
         1.0f, -1.0f, -1.0f,  0.0f,  0.0f, -1.0f, 1.0f, 0.0f, // bottom-right         
         1.0f,  1.0f, -1.0f,  0.0f,  0.0f, -1.0f, 1.0f, 1.0f, // top-right
        -1.0f, -1.0f, -1.0f,  0.0f,  0.0f, -1.0f, 0.0f, 0.0f, // bottom-left
        -1.0f,  1.0f, -1.0f,  0.0f,  0.0f, -1.0f, 0.0f, 1.0f, // top-left
        // front face
        -1.0f, -1.0f,  1.0f,  0.0f,  0.0f,  1.0f, 0.0f, 0.0f, // bottom-left
         1.0f, -1.0f,  1.0f,  0.0f,  0.0f,  1.0f, 1.0f, 0.0f, // bottom-right
         1.0f,  1.0f,  1.0f,  0.0f,  0.0f,  1.0f, 1.0f, 1.0f, // top-right
         1.0f,  1.0f,  1.0f,  0.0f,  0.0f,  1.0f, 1.0f, 1.0f, // top-right
        -1.0f,  1.0f,  1.0f,  0.0f,  0.0f,  1.0f, 0.0f, 1.0f, // top-left
        -1.0f, -1.0f,  1.0f,  0.0f,  0.0f,  1.0f, 0.0f, 0.0f, // bottom-left
        // left face
        -1.0f,  1.0f,  1.0f, -1.0f,  0.0f,  0.0f, 1.0f, 0.0f, // top-right
        -1.0f,  1.0f, -1.0f, -1.0f,  0.0f,  0.0f, 1.0f, 1.0f, // top-left
        -1.0f, -1.0f, -1.0f, -1.0f,  0.0f,  0.0f, 0.0f, 1.0f, // bottom-left
        -1.0f, -1.0f, -1.0f, -1.0f,  0.0f,  0.0f, 0.0f, 1.0f, // bottom-left
        -1.0f, -1.0f,  1.0f, -1.0f,  0.0f,  0.0f, 0.0f, 0.0f, // bottom-right
        -1.0f,  1.0f,  1.0f, -1.0f,  0.0f,  0.0f, 1.0f, 0.0f, // top-right
        // right face
         1.0f,  1.0f,  1.0f,  1.0f,  0.0f,  0.0f, 1.0f, 0.0f, // top-left
         1.0f, -1.0f, -1.0f,  1.0f,  0.0f,  0.0f, 0.0f, 1.0f, // bottom-right
         1.0f,  1.0f, -1.0f,  1.0f,  0.0f,  0.0f, 1.0f, 1.0f, // top-right         
         1.0f, -1.0f, -1.0f,  1.0f,  0.0f,  0.0f, 0.0f, 1.0f, // bottom-right
         1.0f,  1.0f,  1.0f,  1.0f,  0.0f,  0.0f, 1.0f, 0.0f, // top-left
         1.0f, -1.0f,  1.0f,  1.0f,  0.0f,  0.0f, 0.0f, 0.0f, // bottom-left     
        // bottom face
        -1.0f, -1.0f, -1.0f,  0.0f, -1.0f,  0.0f, 0.0f, 1.0f, // top-right
         1.0f, -1.0f, -1.0f,  0.0f, -1.0f,  0.0f, 1.0f, 1.0f, // top-left
         1.0f, -1.0f,  1.0f,  0.0f, -1.0f,  0.0f, 1.0f, 0.0f, // bottom-left
         1.0f, -1.0f,  1.0f,  0.0f, -1.0f,  0.0f, 1.0f, 0.0f, // bottom-left
        -1.0f, -1.0f,  1.0f,  0.0f, -1.0f,  0.0f, 0.0f, 0.0f, // bottom-right
        -1.0f, -1.0f, -1.0f,  0.0f, -1.0f,  0.0f, 0.0f, 1.0f, // top-right
        // top face
        -1.0f,  1.0f, -1.0f,  0.0f,  1.0f,  0.0f, 0.0f, 1.0f, // top-left
         1.0f,  1.0f , 1.0f,  0.0f,  1.0f,  0.0f, 1.0f, 0.0f, // bottom-right
         1.0f,  1.0f, -1.0f,  0.0f,  1.0f,  0.0f, 1.0f, 1.0f, // top-right     
         1.0f,  1.0f,  1.0f,  0.0f,  1.0f,  0.0f, 1.0f, 0.0f, // bottom-right
        -1.0f,  1.0f, -1.0f,  0.0f,  1.0f,  0.0f, 0.0f, 1.0f, // top-left
        -1.0f,  1.0f,  1.0f,  0.0f,  1.0f,  0.0f, 0.0f, 0.0f  // bottom-left        
    };
};

NAMESPACE_END
