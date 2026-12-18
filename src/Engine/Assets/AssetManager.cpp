#include "AssetManager.h"
#include "AssetMemory.h"

#include "ModelUpload.h"
#include <Base/Logger.h>
#include "AssetTypes.h"
#include <RHI/RenderContext.h>
#include <RHI/MemoryStats.h>
#include <algorithm>
#include <cmath>
#include <utility>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <limits>
#include <string_view>
#include <stdexcept>
#include "ImageDecode.h"

NAMESPACE_START

namespace {
SamplerInfo defaultImageSampler() {
    SamplerInfo sampler;
    sampler.mipmapMode = MipmapMode::Linear;
    return sampler;
}

// 图片变体在上传时确定采样器。解码仍按源文件共享，纹理缓存按有效采样设置区分。
std::string imageKey(const std::string& source, bool srgb, const SamplerInfo& sampler) {
    return source + (srgb ? "#srgb" : "#linear") +
        "/" + std::to_string(static_cast<int>(sampler.minFilter)) +
        "/" + std::to_string(static_cast<int>(sampler.magFilter)) +
        "/" + std::to_string(static_cast<int>(sampler.mipmapMode)) +
        "/" + std::to_string(static_cast<int>(sampler.addressMode)) +
        "/" + std::to_string(static_cast<int>(sampler.wrapV()));
}

std::string imageKey(const ModelTextureBinding& binding) {
    return imageKey(binding.source, binding.srgb, binding.sampler);
}

struct ImageUpload {
    TextureDesc desc;
    TextureUpload2D data;
};

ImageUpload describeUpload(const ImagePixels<unsigned char>& image, bool useSrgb, const std::string& source, const SamplerInfo& sampler) {
    const auto width = image.width, height = image.height;
    constexpr std::size_t components = 4;
    TextureDesc desc;
    desc.debugName = source;
    desc.width = static_cast<std::uint32_t>(width);
    desc.height = static_cast<std::uint32_t>(height);
    desc.format = useSrgb ? TextureFormat::RGBA8_SRGB : TextureFormat::RGBA8_UNorm;
    desc.sampler = sampler;

    TextureUpload2D upload;
    upload.pixels = image.pixels.get();
    upload.rowPitchBytes = desc.width * components;
    upload.sizeBytes = upload.rowPitchBytes * desc.height;
    return {desc, upload};
}

std::shared_ptr<Texture2D> uploadDecodedTexture(RenderContext& context, const ImagePixels<unsigned char>& image,
    bool useSrgb, const std::string& source, const SamplerInfo& sampler) {
    if (!image.pixels) {
        Logger::Error("Texture decode failed. source=" + source + ", reason=" + image.error);
        return nullptr;
    }
    const auto [desc, upload] = describeUpload(image, useSrgb, source, sampler);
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

ModelLoadQueue& AssetManager::initializeModelRequests(std::uint64_t generation, std::size_t capacity,
    std::unique_ptr<ModelExecutor> executor, ModelMemoryLimits limits) {
    if (requests_) throw std::logic_error("Model requests already initialized for this project");
    requests_ = std::make_unique<ModelLoadQueue>(*this, generation, capacity, std::move(executor), limits);
    return *requests_;
}

std::optional<ModelRequest> AssetManager::request(ModelSource source, std::uint64_t consumerId,
    ModelLoadMode mode, JobPriority priority) {
    if (!requests_) return {};
    return requests_->request(std::move(source), consumerId, mode, priority);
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
    const std::string key = imageKey(resolvedPath, useSrgb, defaultImageSampler());
    if (auto cached = textureCache_.find(resolvedPath); cached != textureCache_.end()) {
        if (auto texture = cached->second.find(key)) {
            Logger::Info("Texture cache hit. key=" + key);
            return texture;
        }
    }

    Logger::Info("Loading texture. path=" + resolvedPath);
    const auto bytes = readImageBytes(resolvedPath);
    return uploadImage(resolvedPath, bytes.data(), static_cast<int>(bytes.size()), useSrgb, true);
}


std::shared_ptr<Texture2D> AssetManager::loadEmbeddedTexture2D(const std::string& name, const unsigned char* encodedData,
    int dataSize, bool useSrgb) {
    // 调用方的名字可以恰好是文件路径或内嵌引用，不能借此命中文件资源。
    const std::string source = "memory:" + name;
    const std::string key = imageKey(source, useSrgb, defaultImageSampler());
    if (auto cached = textureCache_.find(source); cached != textureCache_.end()) {
        if (auto texture = cached->second.find(key)) {
            Logger::Info("Texture cache hit. key=" + key);
            return texture;
        }
    }

    Logger::Info("Loading embedded texture. key=" + key + ", bytes=" + std::to_string(dataSize));
    return uploadImage(source, encodedData, dataSize, useSrgb, false);
}

bool AssetManager::CachedImage::reconcile(const CachedImage& published) {
    if (digest != published.digest) return revision > published.revision;
    revision = std::max(revision, published.revision);
    for (const auto& [key, texture] : published.variants)
        variants[key] = texture;
    return true;
}

void AssetManager::remember(const std::shared_ptr<Texture2D>& texture, TextureSource source) {
    origins_.insert_or_assign(texture.get(), Origin{texture, std::move(source)});
}

std::optional<TextureSource> AssetManager::textureSource(const std::shared_ptr<Texture2D>& texture) const {
    const auto found = origins_.find(texture.get());
    if (!texture || found == origins_.end() || found->second.texture.lock() != texture) return {};
    return found->second.source;
}

std::shared_ptr<Texture2D> AssetManager::matchingTexture(const TextureVariant& variant) const {
    const auto source = variant.source.key();
    const auto entry = textureCache_.find(source);
    if (entry == textureCache_.end() || entry->second.digest != variant.source.digest) return {};
    return entry->second.find(imageKey(source, variant.srgb, variant.sampler));
}

std::unique_ptr<TextureUpload> AssetManager::submitImage(const TextureVariant& variant,
    const ImagePixels<unsigned char>& pixels) {
    const auto key = imageKey(variant.source.key(), variant.srgb, variant.sampler);
    const auto [desc, data] = describeUpload(pixels, variant.srgb, key, variant.sampler);
    return renderContext_.submitTexture(desc, data);
}

std::shared_ptr<Texture2D> AssetManager::publishImage(const TextureVariant& variant, std::uint64_t revision,
    std::shared_ptr<Texture2D> texture, bool fileBacked) {
    if (!texture || !variant.source.digest) return {};
    const auto source = variant.source.key();
    const auto key = imageKey(source, variant.srgb, variant.sampler);
    CachedImage candidate{*variant.source.digest, revision, {{key, std::move(texture)}}};
    auto found = textureCache_.find(source);
    if (found != textureCache_.end() && !candidate.reconcile(found->second)) return {};
    auto winner = candidate.find(key);
    if (fileBacked) remember(winner, variant.source);
    textureCache_.insert_or_assign(source, std::move(candidate));
    return winner;
}

std::shared_ptr<Texture2D> AssetManager::uploadImage(const std::string& source, const unsigned char* data,
    int size, bool srgb, bool fileBacked) {
    if (!data || size <= 0) {
        Logger::Error("Invalid image bytes. key=" + source);
        return {};
    }
    const auto revision = ++nextRevision_;
    TextureVariant variant{{source, {}, contentDigest(data, size)}, srgb, defaultImageSampler()};
    const auto key = imageKey(source, srgb, variant.sampler);
    auto texture = uploadDecodedTexture(renderContext_, decodeImage(data, size), srgb, key, variant.sampler);
    return publishImage(variant, revision, std::move(texture), fileBacked);
}

std::shared_ptr<Texture2D> AssetManager::loadVariant(TextureVariant variant) {
    if (!variant.valid()) return {};
    auto& source = variant.source;
    source.path = resolvePath(source.path);
    const auto revision = ++nextRevision_;
    auto bytes = source.embedded.empty() ? readImageBytes(source.path) : readModelSnapshot(source.path);
    if (!source.embedded.empty())
        bytes = extractEmbeddedImage(source.path, source.embedded, std::move(bytes));
    if (!fitsImageDecoder(bytes.size())) return {};
    const auto digest = contentDigest(bytes);
    if (source.digest && digest != *source.digest) return {};
    source.digest = digest;
    auto texture = matchingTexture(variant);
    if (!texture) {
        const auto key = imageKey(source.key(), variant.srgb, variant.sampler);
        texture = uploadDecodedTexture(renderContext_, decodeImage(bytes.data(), static_cast<int>(bytes.size())),
            variant.srgb, key, variant.sampler);
    }
    return publishImage(variant, revision, std::move(texture));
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
    Upload candidate{std::move(imported), revision};
    candidate.advance(*this);
    return candidate.published;
}

bool AssetManager::Upload::retire(AssetManager& assets, UploadFrame& stats, bool closing) {
    if (!transfer) return true;
    if (!closing && !transfer->ready()) return false;
    const auto bytes = transfer->stagingBytes();
    if (!closing && !failure && assets.revisions_.at(imported.model->version.key) == revision) {
        const auto& slot = imported.bindings.at(binding);
        auto& image = pendingTextures.at(slot.source).variants.at(imageKey(slot));
        image = transfer->take();
        if (!image) throw std::runtime_error("Model texture unavailable after upload");
        ++binding;
    }
    transfer.reset();
    stats.inFlightBytes -= (std::min)(stats.inFlightBytes, bytes);
    stats.retiredBytes += bytes;
    return true;
}

bool AssetManager::Upload::advance(AssetManager& assets, UploadFrame* stats, UploadBudget budget,
    std::chrono::steady_clock::time_point start, std::size_t stagingLimit) {
    using Clock = std::chrono::steady_clock;
    using Milliseconds = std::chrono::duration<double, std::milli>;
    const auto& model = *imported.model;
    const auto current = [&] { return assets.revisions_.at(model.version.key) == revision; };
    const auto allowed = [&](std::size_t bytes) {
        if (!stats) return true;
        if (!budget.bytes || !(Milliseconds(Clock::now() - start).count() < budget.milliseconds)) return false;
        if (!stats->submittedCount) return true;
        return stats->submittedBytes < budget.bytes && bytes <= budget.bytes - stats->submittedBytes;
    };
    const auto submit = [&](std::size_t bytes, auto operation) {
        const auto before = Clock::now();
        const auto checkDuration = [&] {
            if (stats && Milliseconds(Clock::now() - before).count() > budget.milliseconds) ++stats->slowUploads;
        };
        bool success;
        try {
            success = operation();
        } catch (...) {
            checkDuration();
            throw;
        }
        checkDuration();
        if (success && stats) {
            ++stats->submittedCount;
            stats->submittedBytes += bytes;
            if (bytes > budget.bytes) ++stats->oversized;
        }
        return success;
    };

    while (binding < imported.bindings.size()) {
        if (!current()) return true;
        const auto& slot = imported.bindings[binding];
        const auto key = imageKey(slot);
        const auto& image = imported.images.at(slot.source);
        auto& variants = pendingTextures.try_emplace(slot.source, CachedImage{image.digest, revision, {}}).first->second.variants;
        if (variants.count(key)) {
            ++binding;
            continue;
        }
        const auto cached = assets.textureCache_.find(slot.source);
        if (cached != assets.textureCache_.end() && cached->second.digest == image.digest) {
            if (auto texture = cached->second.find(key)) {
                variants.emplace(key, texture);
                ++binding;
                continue;
            }
        }
        const auto [desc, data] = describeUpload(image.decoded, slot.srgb, key, slot.sampler);
        if (!allowed(data.sizeBytes)) return false;
        // 以实际在途数和本笔像素字节准入。超过上限的单笔只能独占，避免永远等不到额度。
        if (stats && stats->inFlightBytes && (stats->inFlightBytes >= stagingLimit ||
            data.sizeBytes > stagingLimit - stats->inFlightBytes)) {
            ++stats->stagingDeferrals;
            return false;
        }
        auto& pending = variants[key];
        if (stats) {
            if (!submit(data.sizeBytes, [&] {
                transfer = assets.renderContext_.submitTexture(desc, data);
                return bool(transfer);
            })) return true;
            stats->inFlightBytes += transfer->stagingBytes();
            stats->peakStagingBytes = (std::max)(stats->peakStagingBytes, stats->inFlightBytes);
            if (!retire(assets, *stats, false)) return false;
        } else {
            pending = assets.renderContext_.createTexture(desc, &data);
            if (!pending) return true;
            ++binding;
        }
    }

    while (meshIndex < model.meshes.size()) {
        if (!current()) return true;
        auto& mesh = model.meshes[meshIndex];
        if (!mesh) return true;
        const auto bytes = mesh->uploadBytes();
        if (!allowed(bytes)) return false;
        const auto key = model.sourcePath + "#mesh:" + std::to_string(meshIndex);
        if (!submit(bytes, [&] {
            mesh->resource = assets.createMeshResource(key, *mesh);
            return bool(mesh->resource);
        })) {
            Logger::Error("Model asset could not upload geometry. key=" + key);
            return true;
        }
        ++meshIndex;
    }
    if (current()) published = assets.publish(*this);
    return true;
}

std::shared_ptr<ModelAsset> AssetManager::reuseMatching(const ModelImport& imported, std::uint64_t revision) {
    const auto& model = *imported.model;
    const auto cached = modelCache_.find(model.version.key);
    // 身份移动后即使内容相同，也需要按新路径解析依赖。
    if (cached == modelCache_.end() || cached->second->sourcePath != model.sourcePath ||
        cached->second->version.content != model.version.content) return {};

    // 其他模型可能更新了共享贴图。只有全部仍是同一对象与内容才允许直接复用。
    // 任何差异都回到完整候选流程，由发布阶段裁决新旧，不能提前更新部分修订号。
    std::vector<CachedImage*> matched;
    for (const auto& binding : imported.bindings) {
        const auto entry = textureCache_.find(binding.source);
        // 以发布时的导入值核对图片身份。共享编辑可能替换或清空当前槽，不能因此丢弃编辑。
        const auto& original = cached->second->materials.at(binding.materialIndex)->imported;
        if (!original || entry == textureCache_.end() ||
            entry->second.digest != imported.images.at(binding.source).digest) return {};
        const auto& variants = entry->second.variants;
        const auto variant = variants.find(imageKey(binding));
        if (variant == variants.end() || variant->second != (*original).*binding.slot) return {};
        matched.push_back(&entry->second);
    }
    for (auto* image : matched) image->revision = std::max(image->revision, revision);
    meshResourceStats_.cacheHitCount += cached->second->meshes.size();
    return cached->second;
}

std::shared_ptr<ModelAsset> AssetManager::publish(Upload& upload) {
    auto& imported = upload.imported;
    auto& pendingTextures = upload.pendingTextures;
    auto modelAsset = std::move(imported.model);
    const auto& resolvedPath = modelAsset->sourcePath;
    // 同一张图片可由不同模型或导入选项发布。相同内容统一引用，冲突时禁止旧候选回写。
    for (auto& [source, image] : pendingTextures) {
        const auto cached = textureCache_.find(source);
        if (cached != textureCache_.end() && !image.reconcile(cached->second)) return {};
    }
    for (const auto& binding : imported.bindings) {
        auto& slot = modelAsset->materials.at(binding.materialIndex)->material.*binding.slot;
        if (!slot) slot = pendingTextures.at(binding.source).variants.at(imageKey(binding));
        const auto& image = imported.images.at(binding.source);
        remember(slot, {image.embeddedName.empty() ? binding.source : resolvedPath, image.embeddedName, image.digest});
    }
    for (auto& asset : modelAsset->materials) {
        auto& material = asset->material;
        if (material.workflow == MaterialWorkflow::EngineDefault && material.hasSpecularMap())
            material.workflow = MaterialWorkflow::SpecularGlossiness;
        if (material.hasNormalMap()) asset->shader.defines.emplace_back("MATERIAL_NORMAL_MAP");
        asset->imported = std::make_shared<const Material>(material);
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

std::shared_ptr<const MeshAsset> AssetManager::loadProceduralMesh(const std::string& key, const MeshAsset& asset) {
    const auto found = proceduralMeshes_.find(key);
    if (found != proceduralMeshes_.end()) {
        ++meshResourceStats_.cacheHitCount;
        return found->second;
    }
    auto mesh = std::make_shared<MeshAsset>(asset);
    mesh->material.reset();
    mesh->materialKey.clear();
    mesh->meshKey = key;
    if (!mesh->rebuildGeometry()) return nullptr;
    mesh->resource = createMeshResource(key, *mesh);
    if (!mesh->resource) return nullptr;
    proceduralMeshes_.emplace(key, mesh);
    recordMeshUpload(*mesh);
    return mesh;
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
    auto created = std::make_unique<MeshResource>(renderContext_,
        meshAsset.vertices, meshAsset.indices, meshAsset.hasNormals,
        meshAsset.hasTexCoords, meshAsset.hasTangents, meshAsset.hasTexCoords1, meshAsset.indexType, meshAsset.hasSkin);
    auto resource = trackMeshResource(std::move(created));
    if (!resource) Logger::Error("Mesh resource upload failed. key=" + key);
    return resource;
}

std::shared_ptr<MeshResource> AssetManager::trackMeshResource(std::unique_ptr<MeshResource> resource) {
    if (!resource || !resource->isValid()) return {};
    ++residency_->live;
    return {resource.release(), [counts = residency_](MeshResource* mesh) {
        --counts->live;
        ++counts->retired;
        delete mesh;
    }};
}

namespace {
bool sameBasisVector(const glm::vec3& a, const glm::vec3& b) {
    // 未选中的旧数据可能带有 NaN。原样保留的分量不能引入额外的上传段。
    for (int k = 0; k < 3; ++k)
        if (a[k] != b[k] && !(std::isnan(a[k]) && std::isnan(b[k]))) return false;
    return true;
}

bool basisChanged(const MeshAsset& source, const MeshAsset& candidate, std::size_t i) {
    // 新增属性对整条顶点流生效，不能读取旧版尚未启用的字段。
    if (source.hasNormals != candidate.hasNormals || source.hasTangents != candidate.hasTangents) return true;
    const auto& before = source.vertices[i];
    const auto& after = candidate.vertices[i];
    if (candidate.hasNormals && !sameBasisVector(before.normal, after.normal)) return true;
    return candidate.hasTangents && (!sameBasisVector(before.tangent, after.tangent) ||
        !sameBasisVector(before.bitangent, after.bitangent));
}

std::vector<VertexPatch> basisPatches(const MeshAsset& source, const MeshAsset& candidate) {
    std::vector<VertexPatch> patches;
    for (std::size_t i = 0; i < candidate.vertices.size(); ++i) {
        if (!basisChanged(source, candidate, i)) continue;
        if (!patches.empty() && patches.back().firstVertex + patches.back().vertexCount == i)
            ++patches.back().vertexCount;
        else
            patches.push_back({static_cast<std::uint32_t>(i), 1, &candidate.vertices[i]});
    }
    return patches;
}
}

std::shared_ptr<const MeshAsset> AssetManager::editMesh(const MeshAsset& source,
    const std::vector<MeshBasisEdit>& edits) try {
    if (edits.empty() || !source.bvh || !source.resource || !source.resource->matches(renderContext_, source)) return {};
    auto candidate = std::make_shared<MeshAsset>(source);
    // 法线与切线不改变位置和拓扑。先重建各级包围盒和 BVH，后续操作共用已校验的面号。
    if (!candidate->rebuildGeometry()) return {};
    bool changedDuringReplay = false;
    for (std::size_t i = 0; i < edits.size(); ++i) {
        if (!rebuildMeshBasis(*candidate, edits[i])) return {};
        if (i + 1 < edits.size()) {
            for (std::size_t v = 0; !changedDuringReplay && v < candidate->vertices.size(); ++v)
                changedDuringReplay = basisChanged(source, *candidate, v);
        }
    }
    candidate->basisEdits.insert(candidate->basisEdits.end(), edits.begin(), edits.end());
    const auto patches = basisPatches(source, *candidate);
    if (patches.empty()) {
        // 多步回放可能回到初始基底。独立的 CPU 版本保留副本关系，GPU 几何仍可只读共享。
        return changedDuringReplay ? candidate : nullptr;
    }

    std::unique_ptr<MeshResource> created(new MeshResource(*source.resource, candidate->hasNormals,
        candidate->hasTangents, patches));
    candidate->resource = trackMeshResource(std::move(created));
    if (!candidate->resource) {
        Logger::Error("Mesh vertex patch upload failed. key=" + source.meshKey);
        return {};
    }
    recordMeshUpload(*candidate);
    meshResourceStats_.patchCount += patches.size();
    for (const auto& patch : patches) meshResourceStats_.patchBytes += patch.vertexCount * sizeof(MeshVertex);
    return candidate;
} catch (const std::exception& error) {
    Logger::Error("Mesh edit failed. key=" + source.meshKey + ", reason=" + error.what());
    return {};
} catch (...) {
    Logger::Error("Mesh edit failed with unknown exception. key=" + source.meshKey);
    return {};
}

void AssetManager::recordMeshUpload(const MeshAsset& meshAsset) {
    ++meshResourceStats_.resourceCount;
    ++meshResourceStats_.uploadCount;
    meshResourceStats_.vertexCount += meshAsset.vertices.size();
    meshResourceStats_.indexCount += meshAsset.indices.size();
    meshResourceStats_.gpuBufferBytes += meshAsset.uploadBytes();
}

void AssetManager::collectMemory(AssetMemorySurvey& survey) const {
    for (const auto& pair : modelCache_) survey.add(pair.second.get());
    for (const auto& pair : proceduralMeshes_) survey.add(pair.second.get());
    for (const auto& source : environmentSources_) survey.addEncoded(source.source.bytes.get());
    iblCache_.visitSources([&](const auto* hdr) { survey.addEncoded(hdr); });
    if (requests_) requests_->collectMemory(survey);
}

MeshResourceStats AssetManager::getMeshResourceStats() const {
    auto stats = meshResourceStats_;
    stats.liveResources = residency_->live;
    stats.retiredResources = residency_->retired;
    return stats;
}

std::size_t AssetManager::importCacheBytes() const {
    AssetMemorySurvey survey;
    std::unordered_set<const MeshResource*> meshes;
    std::unordered_set<const Texture2D*> textures;
    std::size_t gpu = 0;
    for (const auto& entry : modelCache_) {
        if (!entry.second) continue;
        survey.add(entry.second.get());
        for (const auto& mesh : entry.second->meshes)
            if (mesh && mesh->resource && meshes.insert(mesh->resource.get()).second) gpu += mesh->uploadBytes();
    }
    for (const auto& source : textureCache_)
        for (const auto& entry : source.second.variants)
            if (entry.second && textures.insert(entry.second.get()).second)
                gpu += textureStorageBytes(entry.second->desc());
    return gpu + survey.stats().total();
}

void AssetManager::releaseUnusedModels() {
    for (auto it = modelCache_.begin(); it != modelCache_.end();) {
        if (it->second.use_count() == 1) it = modelCache_.erase(it);
        else ++it;
    }
    // 保留摘要和发布顺序，防止清理期间尚未返回的旧候选回写共享图片。
    for (auto& [source, image] : textureCache_) {
        for (auto it = image.variants.begin(); it != image.variants.end();) {
            if (it->second.use_count() == 1) it = image.variants.erase(it);
            else ++it;
        }
    }
    for (auto it = origins_.begin(); it != origins_.end();) {
        if (it->second.texture.expired()) it = origins_.erase(it);
        else ++it;
    }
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
