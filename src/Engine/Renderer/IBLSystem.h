#pragma once

#include <Base/Constants.h>
#include <memory>
#include <string>

NAMESPACE_START

class Shader;
class AssetManager;
class Geometry;
class RenderContext;
class Texture2D;

class IBLSystem {
public:
    explicit IBLSystem(RenderContext& context);
    ~IBLSystem();

    bool initialize(const std::string& hdrPath, AssetManager& assets);
    static void bindToShader(RenderContext& context, const Shader& shader, const IBLSystem* environment);

    bool isInitialized() const { return initialized_; }
    bool needsShaders() const { return needsShaders_; }
private:
    std::unique_ptr<Geometry> createCubeGeometry();

    bool initialized_ = false;
    bool needsShaders_ = false;
    RenderContext& context_;
    std::unique_ptr<Texture2D> irradianceMap_;
    std::unique_ptr<Texture2D> prefilterMap_;
    std::unique_ptr<Texture2D> brdfLUTTexture_;
};

NAMESPACE_END
