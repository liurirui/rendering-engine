#pragma once

#include <Base/Constants.h>
#include <Assets/IBLCache.h>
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

    // 更新当前环境。成功后可在本批录制中使用新烘焙结果，跨批次复用须先成功提交。
    bool initialize(const std::string& hdrPath, AssetManager& assets);
    static void bindToShader(RenderContext& context, const Shader& shader, const IBLSystem* environment);

    bool isInitialized() const { return initialized_; }
    bool needsShaders() const { return needsShaders_; }
private:
    std::unique_ptr<Geometry> createCubeGeometry();
    IBLEnvironmentMaps bakeEnvironment(const Texture2D& hdr, const std::array<TextureDesc, 3>& textures,
        const std::array<std::shared_ptr<Shader>, 3>& programs);
    std::shared_ptr<const Texture2D> bakeBrdf(const TextureDesc& texture, Shader& shader);

    bool initialized_ = false;
    bool needsShaders_ = false;
    RenderContext& context_;
    IBLEnvironmentMaps environmentMaps_;
    std::shared_ptr<const Texture2D> brdfLUTTexture_;
};

NAMESPACE_END
