#include "AssetManager.h"

#include "Texture2D.h"
#include "Model.h"
#include "Logger.h"
#include "AssetTypes.h"
#include <Renderer/MeshResource.h>
#include <RHI/RenderContext.h>
#include <algorithm>
#include <utility>
#include <cstdlib>

NAMESPACE_START

AssetManager::AssetManager(RenderContext& renderContext, std::string rootPath)
    : renderContext_(renderContext), rootPath_(std::move(rootPath)) {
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

std::shared_ptr<Texture2D> AssetManager::loadTexture2D(const std::string& path, bool useSrgb) {
    // 纹理缓存返回 shared_ptr，材质和 IBL 等多个消费者可以安全共享同一 Texture2D。
    std::string resolvedPath = resolvePath(path);
    const std::string key = resolvedPath + (useSrgb ? "#srgb" : "#linear");
    auto it = textureCache_.find(key);
    if (it != textureCache_.end()) {
        Logger::Info("Texture cache hit. path=" + resolvedPath);
        return it->second;
    }

    Logger::Info("Loading texture. path=" + resolvedPath);
    std::shared_ptr<Texture2D> texture(renderContext_.loadTexture2D(resolvedPath.c_str(), useSrgb));
    if (!texture || !texture->isValid()) return nullptr;
    textureCache_[key] = texture;
    return texture;
}

std::shared_ptr<Texture2D> AssetManager::loadEmbeddedTexture2D(const std::string& imageKey, const unsigned char* encodedData, int dataSize, bool useSrgb) {
    const std::string key = imageKey + (useSrgb ? "#srgb" : "#linear");
    auto it = textureCache_.find(key);
    if (it != textureCache_.end()) {
        Logger::Info("Embedded texture cache hit. key=" + key);
        return it->second;
    }

    Logger::Info("Loading embedded texture. key=" + key + ", bytes=" + std::to_string(dataSize));
    std::shared_ptr<Texture2D> texture(new Texture2D(encodedData, dataSize, useSrgb));
    if (!texture || !texture->isValid()) return nullptr;
    textureCache_[key] = texture;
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
    std::shared_ptr<ModelAsset> modelAsset = Model::loadAsset(resolvedPath, this);
    if (modelAsset) {
        size_t uploadedResources = 0;
        // GPU 上传必须发生在当前 OpenGL Context 有效的线程；未来异步导入需要把这段
        // CPU Import 与 Render Thread Upload 拆成两个阶段。
        for (size_t meshIndex = 0; meshIndex < modelAsset->meshes.size(); ++meshIndex) {
            const std::shared_ptr<MeshAsset>& meshAsset = modelAsset->meshes[meshIndex];
            if (!meshAsset) {
                continue;
            }
            const std::string resourceKey = resolvedPath + "#mesh:" + std::to_string(meshIndex);
            meshAsset->resource = loadMeshResource(resourceKey, *meshAsset);
            if (meshAsset->resource) {
                ++uploadedResources;
            }
        }
        modelCache_[resolvedPath] = modelAsset;
        Logger::Info("Model GPU resources ready. path=" + resolvedPath +
            ", resources=" + std::to_string(uploadedResources));
    }
    else {
        Logger::Error("Model asset load returned null. path=" + resolvedPath);
    }
    return modelAsset;
}

std::shared_ptr<MeshResource> AssetManager::loadMeshResource(const std::string& key, const MeshAsset& meshAsset) {
    auto it = meshResourceCache_.find(key);
    if (it != meshResourceCache_.end()) {
        ++meshResourceStats_.cacheHitCount;
        Logger::Info("Mesh resource cache hit. key=" + key);
        return it->second;
    }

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
    meshResourceCache_[key] = resource;
    meshResourceStats_.resourceCount = meshResourceCache_.size();
    ++meshResourceStats_.uploadCount;
    meshResourceStats_.vertexCount += meshAsset.vertices.size();
    meshResourceStats_.indexCount += meshAsset.indices.size();
    meshResourceStats_.gpuBufferBytes += meshAsset.vertices.size() * sizeof(Mesh::Vertex) +
        meshAsset.indices.size() * sizeof(unsigned int);
    return resource;
}

MeshResourceStats AssetManager::getMeshResourceStats() const {
    MeshResourceStats stats = meshResourceStats_;
    stats.resourceCount = meshResourceCache_.size();
    return stats;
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
