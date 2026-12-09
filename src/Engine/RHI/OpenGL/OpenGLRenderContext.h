#pragma once

#include "../RenderContext.h"

NAMESPACE_START

class OpenGLRenderContext : public RenderContext
{
public:

    std::unique_ptr<Shader> createShader(const std::string& debugName) override;

    std::unique_ptr<Texture2D> createTexture2D(const TextureDesc& desc,
        const TextureUpload2D* initialData = nullptr) override;
    void bindTexture2D(std::uint32_t slot, const Texture2D* texture) override;

    bool prepareFramebuffer(FrameBufferInfo& fbo) override;
    bool beginRendering(FrameBufferInfo& fbo) override;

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

private:
    class Texture;
    unsigned int textureName(const Texture2D* texture, TextureUsage requiredUsage) const;
};


NAMESPACE_END

