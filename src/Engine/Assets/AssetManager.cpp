#include "AssetManager.h"

#include "ModelImporter.h"
#include <Base/Logger.h>
#include "AssetTypes.h"
#include <RHI/RenderContext.h>
#include <algorithm>
#include <utility>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <limits>
#include <string_view>
#include "ImageDecode.h"

NAMESPACE_START

namespace {
std::shared_ptr<Texture2D> uploadDecodedTexture(RenderContext& context, const ImagePixels<unsigned char>& image,
    bool useSrgb, const std::string& source) {
    if (!image.pixels) {
        Logger::Error("Texture decode failed. source=" + source + ", reason=" + image.error);
        return nullptr;
    }
    const auto width = image.width, height = image.height;
    constexpr std::size_t components = 4;
    TextureDesc desc;
    desc.debugName = source;
    desc.width = static_cast<std::uint32_t>(width);
    desc.height = static_cast<std::uint32_t>(height);
    desc.format = useSrgb ? TextureFormat::RGBA8_SRGB : TextureFormat::RGBA8_UNorm;
    desc.sampler.mipmapMode = MipmapMode::Linear;

    TextureUpload2D upload;
    upload.pixels = image.pixels.get();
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

std::unique_ptr<Texture2D> AssetManager::loadEnvironmentTexture(const std::string& path) {
    const auto source = readEnvironmentSource(path);
    if (!source.bytes) {
        Logger::Error("HDR texture could not be read. path=" + source.path);
        return {};
    }
    SamplerInfo sampler;
    sampler.addressMode = SamplerAddressMode::ClampToEdge;
    return loadEnvironmentTexture(source, sampler);
}

EnvironmentHdrSource AssetManager::readEnvironmentSource(const std::string& path) {
    if (path.empty()) return {};
    const auto resolved = resolvePath(path);
    const std::filesystem::path file(resolved);
    std::error_code error;
    const auto modified = std::filesystem::last_write_time(file, error);
    if (error) return {resolved, {}};
    const auto byteCount = std::filesystem::file_size(file, error);
    if (error || !byteCount || byteCount > static_cast<std::uintmax_t>((std::numeric_limits<int>::max)())) return {resolved, {}};
    const auto found = std::find_if(environmentSources_.begin(), environmentSources_.end(), [&](const EnvironmentSourceEntry& entry) {
        return entry.source.path == resolved;
    });
    // 路径、修改时间和长度只用于避免逐帧读取文件；烘焙键由实际读取的内容决定。
    if (found != environmentSources_.end() && found->modified == modified && found->byteCount == byteCount) {
        environmentSources_.splice(environmentSources_.begin(), environmentSources_, found);
        return found->source;
    }
    if (found != environmentSources_.end()) environmentSources_.erase(found);
    std::ifstream input(file, std::ios::binary);
    if (!input) return {resolved, {}};
    auto bytes = std::make_shared<EnvironmentHdrBytes>(static_cast<std::size_t>(byteCount));
    if (!input.read(reinterpret_cast<char*>(bytes->data()), static_cast<std::streamsize>(byteCount))) return {resolved, {}};
    environmentSources_.push_front({{resolved, std::move(bytes)}, modified, byteCount});
    constexpr std::size_t maxRecentSources = 4;
    if (environmentSources_.size() > maxRecentSources) environmentSources_.pop_back();
    return environmentSources_.front().source;
}

std::unique_ptr<Texture2D> AssetManager::loadEnvironmentTexture(const EnvironmentHdrSource& source, const SamplerInfo& sampler) {
    if (source.decodeRejected || !source.bytes || source.bytes->empty() ||
        source.bytes->size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return {};
    const auto snapshot = std::find_if(environmentSources_.begin(), environmentSources_.end(), [&](const EnvironmentSourceEntry& entry) {
        return entry.source.bytes == source.bytes;
    });
    if (snapshot != environmentSources_.end() && snapshot->source.decodeRejected) return {};
    const auto decoded = decodeHdrImage(source.bytes->data(), static_cast<int>(source.bytes->size()));
    const auto width = decoded.width, height = decoded.height;
    const auto& pixels = decoded.pixels;
    constexpr std::size_t pixelBytes = 4 * sizeof(float);
    if (!pixels) {
        const std::string_view reason(decoded.error);
        // 兼容路径可能覆盖分配错误文本。只对已明确诊断且没有分配失败的快照保留失败状态。
        const bool rejectedContent = !decoded.allocationFailed && !reason.empty() && reason != "outofmem" && reason != "Out of memory";
        if (rejectedContent && snapshot != environmentSources_.end()) snapshot->source.decodeRejected = true;
        Logger::Error("HDR texture could not be decoded. path=" + source.path + ", reason=" +
            (reason.empty() ? "unknown" : std::string(reason)) + (decoded.allocationFailed ? ", allocation failed" : ""));
        return nullptr;
    }

    // 等距柱状全景图按底部为首行上传，才能与采样方向一致。
    const auto rowElements = static_cast<std::size_t>(width) * 4;
    for (int row = 0; row < height / 2; ++row) {
        float* front = pixels.get() + row * rowElements;
        float* back = pixels.get() + (height - row - 1) * rowElements;
        std::swap_ranges(front, front + rowElements, back);
    }

    TextureDesc desc;
    desc.debugName = source.path;
    desc.width = static_cast<std::uint32_t>(width);
    desc.height = static_cast<std::uint32_t>(height);
    desc.format = TextureFormat::RGBA32_Float;
    desc.sampler = sampler;
    TextureUpload2D upload;
    upload.pixels = pixels.get();
    upload.rowPitchBytes = static_cast<std::size_t>(width) * pixelBytes;
    upload.sizeBytes = upload.rowPitchBytes * height;
    return renderContext_.createTexture2D(desc, &upload);
}

std::shared_ptr<Texture2D> AssetManager::loadTexture2D(const std::string& path, bool useSrgb) {
    // 纹理缓存返回 shared_ptr，材质和 IBL 等多个消费者可以安全共享同一 Texture2D。
    std::string resolvedPath = resolvePath(path);
    const std::string key = resolvedPath + (useSrgb ? "#srgb" : "#linear");
    if (auto cached = textureCache_.find(key); cached != textureCache_.end()) {
        Logger::Info("Texture cache hit. path=" + resolvedPath);
        return cached->second.texture;
    }

    Logger::Info("Loading texture. path=" + resolvedPath);
    const auto bytes = readImageBytes(resolvedPath);
    return uploadImage(key, bytes.data(), static_cast<int>(bytes.size()), useSrgb);
}


std::shared_ptr<Texture2D> AssetManager::loadEmbeddedTexture2D(const std::string& imageKey, const unsigned char* encodedData,
    int dataSize, bool useSrgb) {
    const std::string key = imageKey + (useSrgb ? "#srgb" : "#linear");
    if (auto cached = textureCache_.find(key); cached != textureCache_.end()) {
        Logger::Info("Embedded texture cache hit. key=" + key);
        return cached->second.texture;
    }

    Logger::Info("Loading embedded texture. key=" + key + ", bytes=" + std::to_string(dataSize));
    return uploadImage(key, encodedData, dataSize, useSrgb);
}

std::shared_ptr<Texture2D> AssetManager::uploadImage(const std::string& key, const unsigned char* data, int size, bool srgb) {
    if (!data || size <= 0) {
        Logger::Error("Invalid image bytes. key=" + key);
        return {};
    }
    const auto revision = ++nextRevision_;
    const auto digest = contentDigest(data, size);
    auto texture = uploadDecodedTexture(renderContext_, decodeImage(data, size), srgb, key);
    if (!texture) return {};
    // 设备调用期间可能已重入发布。相同字节复用赢家，旧内容不得越过较新的发布。
    const auto entry = textureCache_.try_emplace(key, CachedImage{digest, revision, texture}).first;
    return entry->second.digest == digest ? entry->second.texture : nullptr;
}


std::shared_ptr<ModelAsset> AssetManager::loadModelAsset(const std::string& path) {
    // 模型缓存命中后直接返回导入资产；实例化阶段只创建场景对象，避免再次运行 Assimp。
    return loadModelAsset(ModelSource{path});
}

std::shared_ptr<ModelAsset> AssetManager::loadModelAsset(ModelSource source) {
    if (source.path.empty()) return {};
    source.path = resolvePath(source.path);
    const auto& resolvedPath = source.path;
    auto it = modelCache_.find(source.key());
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

    return reimportModelAsset(std::move(source));
}

void AssetManager::cancelModelImport(ModelSource source) {
    if (source.path.empty()) return;
    source.path = resolvePath(source.path);
    revisions_[source.key()] = ++nextRevision_;
}

std::shared_ptr<ModelAsset> AssetManager::reimportModelAsset(ModelSource source) {
    if (source.path.empty()) return {};
    source.path = resolvePath(source.path);
    const auto revision = ++nextRevision_;
    revisions_[source.key()] = revision;
    auto imported = importModelAsset(source);
    return imported ? uploadModel(std::move(*imported), revision) : nullptr;
}

std::shared_ptr<ModelAsset> AssetManager::uploadModel(ModelImport&& imported, std::uint64_t revision) {
    auto modelAsset = std::move(imported.model);
    const auto& resolvedPath = modelAsset->sourcePath;
    const auto current = [&] { return revisions_.at(modelAsset->version.key) == revision; };
    TextureCache pendingTextures;
    for (const auto& binding : imported.bindings) {
        if (!current()) return {};
        const auto key = binding.source + (binding.srgb ? "#srgb" : "#linear");
        const auto& image = imported.images.at(binding.source);
        if (!image.decoded.pixels || pendingTextures.count(key)) continue;
        const auto cached = textureCache_.find(key);
        std::shared_ptr<Texture2D> texture;
        if (cached != textureCache_.end() && cached->second.digest == image.digest)
            texture = cached->second.texture;
        else texture = uploadDecodedTexture(renderContext_, image.decoded, binding.srgb, key);
        if (!texture) return {};
        pendingTextures.emplace(key, CachedImage{image.digest, revision, std::move(texture)});
    }

    // 导入的网格由 ModelAsset 持有。导入中止时，网格和纹理均不对外发布。
    for (std::size_t i = 0; i < modelAsset->meshes.size(); ++i) {
        if (!current()) return {};
        auto& mesh = modelAsset->meshes[i];
        const std::string key = resolvedPath + "#mesh:" + std::to_string(i);
        if (!mesh || !(mesh->resource = createMeshResource(key, *mesh))) {
            Logger::Error("Model asset could not upload geometry. key=" + key);
            return nullptr;
        }
    }

    // 最后一次设备调用期间也可能撤销或被新版本超越。预留桶与节点后再整体切换，旧引用在切换完成后释放。
    if (!current()) return {};
    // 同一张图片可由不同模型或导入选项发布。相同内容统一引用，冲突时禁止旧候选回写。
    for (auto& [key, image] : pendingTextures) {
        const auto cached = textureCache_.find(key);
        if (cached == textureCache_.end()) continue;
        if (cached->second.digest == image.digest) {
            image.texture = cached->second.texture;
            image.revision = std::max(image.revision, cached->second.revision);
        } else if (cached->second.revision > revision) return {};
    }
    for (const auto& binding : imported.bindings) {
        auto& slot = modelAsset->materials.at(binding.materialIndex)->material.*binding.slot;
        const auto texture = pendingTextures.find(binding.source + (binding.srgb ? "#srgb" : "#linear"));
        if (!slot && texture != pendingTextures.end()) slot = texture->second.texture;
    }
    for (auto& asset : modelAsset->materials) {
        auto& material = asset->material;
        if (material.workflow == MaterialWorkflow::EngineDefault && material.hasSpecularMap())
            material.workflow = MaterialWorkflow::SpecularGlossiness;
        if (material.hasNormalMap()) asset->shader.defines.emplace_back("MATERIAL_NORMAL_MAP");
    }

    decltype(modelCache_) pendingModel{{modelAsset->version.key, modelAsset}};
    textureCache_.reserve(textureCache_.size() + pendingTextures.size());
    modelCache_.reserve(modelCache_.size() + 1);
    textureCache_.merge(pendingTextures);
    for (auto& [key, image] : pendingTextures) std::swap(textureCache_.at(key), image);
    modelCache_.merge(pendingModel);
    if (!pendingModel.empty()) std::swap(modelCache_.at(modelAsset->version.key), pendingModel.begin()->second);
    for (const auto& mesh : modelAsset->meshes) recordMeshUpload(*mesh);
    // 缓存切换即发布成功。日志分配或输出失败不能把已发布的版本报告为失败。
    try {
        Logger::Info("Model GPU resources ready. path=" + resolvedPath +
            ", resources=" + std::to_string(modelAsset->meshes.size()));
    } catch (...) {
        std::fputs("Model published but logging failed.\n", stderr);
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
