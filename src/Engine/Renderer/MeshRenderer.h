#pragma once
#include <Base/Constants.h>
#include <RHI/RenderContext.h>
#include <Renderer/RenderGraph/RenderGraphResource.h>
#include <unordered_map>
#include <memory>
#include"Base/Renderable.h"
#include "Renderer/RenderQueue.h"
class RenderGraph;

NAMESPACE_START

class AssetManager;
class Camera;
class Shader;
class Texture2D;
struct MaterialAsset;
class DirectionLight;
class PointLight;
class Scene;
class IBLSystem;
class RenderTarget;
class MeshRenderer {
public:
    friend class Scene;
    MeshRenderer(RenderContext& renderContext, AssetManager& assetManager);
    ~MeshRenderer();
    virtual void render(Scene& scene, Camera* camera, RenderGraph& rg);
    RenderGraphResourceHandle addShadowPass(Scene& scene, const std::shared_ptr<RenderQueue>& renderQueue, RenderGraph& rg);
    void resize(int width, int height);
    void setFloorTexture(const std::shared_ptr<Texture2D>& texture);
    // 设置场景 HDR 颜色附件的清屏颜色；最终画面由该附件经过 Tone Mapping 输出。
    void setSceneClearColor(const glm::vec4& color);
    unsigned int getTargetColorTextureID(int  attachment);
    FrameBufferInfo* getTargetFrameBuffer();
    const RenderStats& getRenderStats() const { return lastRenderStats_; }

    //Model mesh textures that need to be stored in advance
    std::unordered_map<std::string, Texture2D*> ColorTextureMap;

private:
    //shader
    RenderContext& renderContext_;
    AssetManager& assetManager_;
    std::shared_ptr<Shader> defaultLitShader;
    std::shared_ptr<Shader> lightDebugShader;
    std::shared_ptr<Shader> depthMapShader;

    // Main HDR scene target. Attachment ownership and resizing are centralized here.
    std::unique_ptr<RenderTarget> sceneTarget_;
    std::shared_ptr<MaterialAsset> floorMaterial_;
    std::unique_ptr<IBLSystem> iblSystem_;
    RenderStats lastRenderStats_;
    bool hasLoggedRenderStats_ = false;

  

    //Render pipeline status
    GraphicsPipeline graphicsPipeline, graphicsPipeline_DepthMap;
    DepthStencilState depthStencilState;

    //Accept  Scene's RenderableContainer reference
    const std::vector<Renderable*> translucentMeshes;  
    const std::vector<Renderable*> opaqueMeshes;       
    
    //cube
    unsigned int cubeVAO=0,cubeVBO=0;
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
    unsigned int planeVAO = 0, planeVBO = 0;
    float planeVertices[48] = {
        // positions            // normals         // texcoords
        -25.0f, -0.01f, -25.0f,  0.0f, 1.0f, 0.0f,   0.0f, 25.0f,
        -25.0f, -0.01f,  25.0f,  0.0f, 1.0f, 0.0f,   0.0f,  0.0f,
         25.0f, -0.01f,  25.0f,  0.0f, 1.0f, 0.0f,  25.0f,  0.0f,

         -25.0f, -0.01f, -25.0f,  0.0f, 1.0f, 0.0f,   0.0f, 25.0f,
         25.0f, -0.01f,  25.0f,  0.0f, 1.0f, 0.0f,  25.0f,  0.0f,
         25.0f, -0.01f, -25.0f,  0.0f, 1.0f, 0.0f,  25.0f, 25.0f
    };
};

NAMESPACE_END
