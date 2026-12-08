#pragma once

#include "../RenderContext.h"

NAMESPACE_START

class Shader;
class Camera;

class OpenGLRenderContext : public RenderContext
{
public:

    OpenGLRenderContext();

    virtual Texture2D* createTexture2D(const TextureUsage& usage, const TextureFormat& textureFormat, const int width, const int height, const SamplerInfo& samplerInfo = defaultSampler) override;
    virtual Texture2D* loadTexture2D(const char* path, bool useSrgb = false) override;
    virtual void bindTexture(unsigned int bufferID, unsigned int bindingIndex) override;

    virtual void beginRendering(FrameBufferInfo& fbo) override;

    virtual void endRendering() override;

    virtual void drawLines(int first, int numVertex) override;

    virtual void drawArrays(int first, int numVertex) override;

    virtual void drawElements(unsigned int count, const void* indices) override;

    //virtual void setClearColor(float r, float g, float b, float a) override;

    virtual void setDepthStencilState(const DepthStencilState& depthStencilState) override;

    virtual void bindPipeline(GraphicsPipeline& pipeline) override;

    virtual unsigned int createVertexBuffer(const void* data, int sizeInByte) override;

    virtual unsigned int createVertexArray(unsigned int vertexBufferID) override;

    virtual unsigned int createVertexArray(unsigned int vertexBufferID, unsigned int indexBufferID) override;

    virtual void bindIndexBuffer(unsigned int bufferID) override;

    virtual unsigned int createIndexBuffer(const void* data, int sizeInByte) override;

    virtual void setUpVertexBufferLayoutInfo(unsigned int vertexBufferID, unsigned int vertexBufferLayoutID, int size, int stride, int location, int offset = 0) override;

   // virtual void setClearAction(unsigned int action) override;

    virtual void bindVertexBuffer(unsigned int bufferID) override;

    virtual void bindVertexArray(unsigned int vaoID) override;
     
    virtual void deleteVertexBuffer(unsigned int bufferID) override;

    virtual void deleteIndexBuffer(unsigned int bufferID) override;

    virtual void deleteVertexArray(unsigned int vaoID) override;

    // UBO
    virtual unsigned int createUniformBuffer(const void* data, size_t size) override;

    virtual void updateUniformBuffer(unsigned int uboID, const void* data, size_t size, size_t offset = 0) override;

    virtual void bindUniformBuffer(unsigned int uboID, unsigned int bindingPoint) override;

    virtual void deleteUniformBuffer(unsigned int uboID) override;

    virtual void bindUniformBlock(unsigned int programID, const char* blockName, unsigned int bindingPoint) override;

    virtual ~OpenGLRenderContext();



};


NAMESPACE_END

