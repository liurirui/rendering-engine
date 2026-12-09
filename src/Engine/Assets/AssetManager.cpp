#include "AssetManager.h"

#include "ModelImporter.h"
#include <Base/Logger.h>
#include "AssetTypes.h"
#include <RHI/RenderContext.h>
#include <algorithm>
#include <utility>
#include <cstdlib>
#include <limits>
#include <stb_image.h>

NAMESPACE_START

namespace {
std::shared_ptr<Texture2D> uploadDecodedTexture(RenderContext& context, stbi_uc* decoded,
    int width, int height, bool useSrgb, const std::string& source) {
    std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(decoded, stbi_image_free);
    if (!pixels) {
        const char* reason = stbi_failure_reason();
        Logger::Error("Texture decode failed. source=" + source + ", reason=" + (reason ? reason : "unknown"));
        return nullptr;
    }

    constexpr std::size_t components = 4;
    constexpr auto maxBytes = (std::numeric_limits<std::size_t>::max)();
    if (width <= 0 || height <= 0 || static_cast<std::size_t>(width) > maxBytes / components / height) {
        Logger::Error("Invalid decoded texture dimensions. source=" + source);
        return nullptr;
    }

    TextureDesc desc;
    desc.debugName = source;
    desc.width = static_cast<std::uint32_t>(width);
    desc.height = static_cast<std::uint32_t>(height);
    desc.format = useSrgb ? TextureFormat::RGBA8_SRGB : TextureFormat::RGBA8_UNorm;
    desc.sampler.mipmapMode = MipmapMode::Linear;

    TextureUpload2D upload;
    upload.pixels = pixels.get();
    upload.rowPitchBytes = desc.width * components;
    upload.sizeBytes = upload.rowPitchBytes * desc.height;
    auto texture = context.createTexture2D(desc, &upload);
    if (!texture) {
        Logger::Error("Texture upload failed. source=" + source);
        return nullptr;
    }
    return std::shared_ptr<Texture2D>(std::move(texture));
}
}

AssetManager::AssetManager(RenderContext& renderContext, std::string rootPath)
    : renderContext_(renderContext), rootPath_(std::move(rootPath)), shaderLibrary_(renderContext) {
    std::replace(rootPath_.begin(), rootPath_.end(), '\\', '/');
    while (!rootPath_.empty() && rootPath_.back() == '/') {
        rootPath_.pop_back();
    }
    shaderLibrary_.setRootPath(rootPath_);
}

std::string AssetManager::resolvePath(const std::string& relativePath) const {
    std::string normalized = relativePath;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    const bool absolute = (!normalized.empty() && normalized.front() == '/') ||
        (normalized.size() > 1 && normalized[1] == ':');
    const std::string combined = absolute ? normalized : rootPath_ + "/" + normalized;
    char fullPath[32768];
    if (_fullpath(fullPath, combined.c_str(), sizeof(fullPath))) {
        normalized = fullPath;
        std::replace(normalized.begin(), normalized.end(), '\\', '/');
        return normalized;
    }
    return combined;

}

std::shared_ptr<Texture2D> AssetManager::findCachedTexture(const TextureCache& target, const std::string& key) const {
    const auto cached = textureCache_.find(key);
    if (cached != textureCache_.end()) return cached->second;
    if (&target == &textureCache_) return nullptr;
    const auto staged = target.find(key);
    return staged == target.end() ? nullptr : staged->second;
}

std::shared_ptr<Texture2D> AssetManager::loadTexture2D(const std::string& path, bool useSrgb) {
    return loadTexture2D(path, useSrgb, textureCache_);
}

std::unique_ptr<Texture2D> AssetManager::loadEnvironmentTexture(const std::string& path) {
    const auto source = resolvePath(path);
    int width = 0, height = 0, channels = 0;
    std::unique_ptr<float, decltype(&stbi_image_free)> pixels(
        stbi_loadf(source.c_str(), &width, &height, &channels, STBI_rgb_alpha), stbi_image_free);
    constexpr std::size_t pixelBytes = 4 * sizeof(float);
    if (!pixels || width <= 0 || height <= 0 ||
        static_cast<std::size_t>(width) > (std::numeric_limits<std::size_t>::max)() / pixelBytes / height) {
        Logger::Error("HDR texture could not be decoded. path=" + source);
        return nullptr;
    }

    // Equirectangular capture expects the first uploaded row at the lower edge.
    const auto rowElements = static_cast<std::size_t>(width) * 4;
    for (int row = 0; row < height / 2; ++row) {
        float* front = pixels.get() + row * rowElements;
        float* back = pixels.get() + (height - row - 1) * rowElements;
        std::swap_ranges(front, front + rowElements, back);
    }

    TextureDesc desc;
    desc.debugName = source;
    desc.width = static_cast<std::uint32_t>(width);
    desc.height = static_cast<std::uint32_t>(height);
    desc.format = TextureFormat::RGBA32_Float;
    desc.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    TextureUpload2D upload;
    upload.pixels = pixels.get();
    upload.rowPitchBytes = static_cast<std::size_t>(width) * pixelBytes;
    upload.sizeBytes = upload.rowPitchBytes * height;
    return renderContext_.createTexture2D(desc, &upload);
}

std::shared_ptr<Texture2D> AssetManager::loadTexture2D(const std::string& path, bool useSrgb, TextureCache& target) {
    // 纹理缓存返回 shared_ptr，材质和 IBL 等多个消费者可以安全共享同一 Texture2D。
    std::string resolvedPath = resolvePath(path);
    const std::string key = resolvedPath + (useSrgb ? "#srgb" : "#linear");
    if (auto texture = findCachedTexture(target, key)) {
        Logger::Info("Texture cache hit. path=" + resolvedPath);
        return texture;
    }

    Logger::Info("Loading texture. path=" + resolvedPath);
    int width = 0;
    int height = 0;
    // The bundled PNM decoder always writes the source channel count.
    int channels = 0;
    auto* decoded = stbi_load(resolvedPath.c_str(), &width, &height, &channels, STBI_rgb_alpha);
    auto texture = uploadDecodedTexture(renderContext_, decoded, width, height, useSrgb, key);
    if (!texture) return nullptr;
    target.emplace(key, texture);
    return texture;
}

std::shared_ptr<Texture2D> AssetManager::loadEmbeddedTexture2D(const std::string& imageKey, const unsigned char* encodedData, int dataSize, bool useSrgb) {
    return loadEmbeddedTexture2D(imageKey, encodedData, dataSize, useSrgb, textureCache_);
}

std::shared_ptr<Texture2D> AssetManager::loadEmbeddedTexture2D(const std::string& imageKey, const unsigned char* encodedData,
    int dataSize, bool useSrgb, TextureCache& target) {
    const std::string key = imageKey + (useSrgb ? "#srgb" : "#linear");
    if (auto texture = findCachedTexture(target, key)) {
        Logger::Info("Embedded texture cache hit. key=" + key);
        return texture;
    }

    Logger::Info("Loading embedded texture. key=" + key + ", bytes=" + std::to_string(dataSize));
    if (!encodedData || dataSize <= 0) {
        Logger::Error("Invalid embedded texture data. key=" + key);
        return nullptr;
    }
    int width = 0;
    int height = 0;
    int channels = 0;
    auto* decoded = stbi_load_from_memory(encodedData, dataSize, &width, &height, &channels, STBI_rgb_alpha);
    auto texture = uploadDecodedTexture(renderContext_, decoded, width, height, useSrgb, key);
    if (!texture) return nullptr;
    target.emplace(key, texture);
    return texture;
}


std::shared_ptr<ModelAsset> AssetManager::loadModelAsset(const std::string& path) {
    // 模型缓存命中后直接返回导入资产；实例化阶段只创建场景对象，避免再次运行 Assimp。
    std::string resolvedPath = resolvePath(path);
    auto it = modelCache_.find(resolvedPath);
    if (it != modelCache_.end()) {
        // 统计模型级复用：这里不会再次进入 loadMeshResource，因此需要单独记录命中。
        for (const std::shared_ptr<MeshAsset>& meshAsset : it->second->meshes) {
            if (meshAsset && meshAsset->resource) {
                ++meshResourceStats_.cacheHitCount;
            }
        }
        Logger::Info("Model cache hit. path=" + resolvedPath);
        return it->second;
    }

    Logger::Info("Loading model asset. path=" + resolvedPath);
    TextureCache pendingTextures;
    const ModelTextureRequests textures{
        [this, &pendingTextures](const std::string& texturePath, bool useSrgb) {
            return loadTexture2D(texturePath, useSrgb, pendingTextures);
        },
        [this, &pendingTextures](const std::string& key, const unsigned char* data, int size, bool useSrgb) {
            return loadEmbeddedTexture2D(key, data, size, useSrgb, pendingTextures);
        },
    };
    auto modelAsset = importModelAsset(resolvedPath, textures);
    if (!modelAsset) {
        Logger::Error("Model asset load returned null. path=" + resolvedPath);
        return nullptr;
    }

    // Imported meshes are owned by their ModelAsset. An aborted import publishes no mesh or texture.
    for (std::size_t i = 0; i < modelAsset->meshes.size(); ++i) {
        auto& mesh = modelAsset->meshes[i];
        const std::string key = resolvedPath + "#mesh:" + std::to_string(i);
        if (!mesh || !(mesh->resource = createMeshResource(key, *mesh))) {
            Logger::Error("Model asset could not upload geometry. key=" + key);
            return nullptr;
        }
    }

    textureCache_.insert(pendingTextures.begin(), pendingTextures.end());
    modelCache_.emplace(resolvedPath, modelAsset);
    for (const auto& mesh : modelAsset->meshes) recordMeshUpload(*mesh);
    Logger::Info("Model GPU resources ready. path=" + resolvedPath +
        ", resources=" + std::to_string(modelAsset->meshes.size()));
    return modelAsset;
}

std::shared_ptr<MeshResource> AssetManager::loadMeshResource(const std::string& key, const MeshAsset& meshAsset) {
    auto it = meshResourceCache_.find(key);
    if (it != meshResourceCache_.end()) {
        ++meshResourceStats_.cacheHitCount;
        Logger::Info("Mesh resource cache hit. key=" + key);
        return it->second;
    }

    auto resource = createMeshResource(key, meshAsset);
    if (!resource) return nullptr;
    meshResourceCache_.emplace(key, resource);
    recordMeshUpload(meshAsset);
    return resource;
}

std::shared_ptr<MeshResource> AssetManager::createMeshResource(const std::string& key, const MeshAsset& meshAsset) {
    Logger::Info("Uploading mesh resource. key=" + key +
        ", vertices=" + std::to_string(meshAsset.vertices.size()) +
        ", indices=" + std::to_string(meshAsset.indices.size()));
    std::shared_ptr<MeshResource> resource(new MeshResource(renderContext_,
        meshAsset.vertices, meshAsset.indices, meshAsset.hasNormals,
        meshAsset.hasTexCoords, meshAsset.hasTangents));
    if (!resource->isValid()) {
        Logger::Error("Mesh resource upload failed. key=" + key);
        return nullptr;
    }
    return resource;
}

void AssetManager::recordMeshUpload(const MeshAsset& meshAsset) {
    ++meshResourceStats_.resourceCount;
    ++meshResourceStats_.uploadCount;
    meshResourceStats_.vertexCount += meshAsset.vertices.size();
    meshResourceStats_.indexCount += meshAsset.indices.size();
    meshResourceStats_.gpuBufferBytes += meshAsset.vertices.size() * sizeof(MeshVertex) +
        meshAsset.indices.size() * sizeof(unsigned int);
}

MeshResourceStats AssetManager::getMeshResourceStats() const {
    return meshResourceStats_;
}

void AssetManager::logMeshResourceStats() const {
    const MeshResourceStats stats = getMeshResourceStats();
    Logger::Info("Mesh resource stats. resources=" + std::to_string(stats.resourceCount) +
        ", uploads=" + std::to_string(stats.uploadCount) +
        ", cacheHits=" + std::to_string(stats.cacheHitCount) +
        ", vertices=" + std::to_string(stats.vertexCount) +
        ", indices=" + std::to_string(stats.indexCount) +
        ", gpuBufferBytes=" + std::to_string(stats.gpuBufferBytes));
}
NAMESPACE_END
