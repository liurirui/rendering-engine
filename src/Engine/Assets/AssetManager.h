#pragma once

#include <Base/Constants.h>
#include "IBLCache.h"
#include "AssetIdentity.h"
#include "TextureSource.h"
#include "ModelLoadQueue.h"
#include "MeshBasis.h"
#include "ShaderLibrary.h"
#include <filesystem>
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

NAMESPACE_START

struct ModelAsset;
struct ModelImport;
class AssetMemorySurvey;
struct MeshAsset;
class RenderContext;
class Texture2D;
class MeshResource;
class TextureUpload;
template<class T> struct ImagePixels;

struct MeshResourceStats {
    // 既有计数累计已发布的几何。以下两项按对象寿命计数，包含已创建的候选。
    size_t liveResources = 0;
    size_t retiredResources = 0;
    size_t resourceCount = 0;
    size_t uploadCount = 0;
    size_t cacheHitCount = 0;
    size_t vertexCount = 0;
    size_t indexCount = 0;
    // 按每个上传版本的完整顶点与索引逻辑大小累计，共享的索引也计入各版本。
    size_t gpuBufferBytes = 0;
    // 几何编辑实际从 CPU 上传的合并段数与字节数，不含设备内复制。
    size_t patchCount = 0;
    size_t patchBytes = 0;
};

class AssetManager {
public:
    // AssetManager 是 CPU 资源和 GPU 资源的统一入口；调用者不需要知道
    // Assimp、stb_image 或 OpenGL 对象具体在哪一步创建。
    AssetManager(RenderContext& renderContext, std::string rootPath);

    // 队列借用管理器，项目存续期间两者的地址必须稳定。
    AssetManager(const AssetManager&) = delete;
    AssetManager& operator=(const AssetManager&) = delete;
    AssetManager(AssetManager&&) = delete;
    AssetManager& operator=(AssetManager&&) = delete;

    // 设备线程为本项目初始化一次。返回的队列由管理器持有，宿主通过它轮询、取消并排空。
    ModelLoadQueue& initializeModelRequests(std::uint64_t generation, std::size_t capacity,
        std::unique_ptr<ModelExecutor> executor, ModelMemoryLimits limits = {});
    const ModelLoadQueue* modelRequests() const { return requests_.get(); }
    // 未初始化、已关闭、输入无效或容量耗尽时不受理。显式重导请传 Reimport。
    std::optional<ModelRequest> request(ModelSource source, std::uint64_t consumerId,
        ModelLoadMode mode = ModelLoadMode::ReuseMatching, JobPriority priority = JobPriority::Interactive);

    bool cancel(const ModelRequest& ticket) { return requests_ && requests_->cancel(ticket); }
    std::size_t pendingRequests() const { return requests_ ? requests_->pending() : 0; }

    const std::string& getRootPath() const { return rootPath_; }
    std::string resolvePath(const std::string& relativePath) const;

    std::shared_ptr<Texture2D> loadTexture2D(const std::string& path, bool useSrgb = false);
    // 同步读取并核对图源版本。仅可在设备线程调用。
    std::shared_ptr<Texture2D> loadVariant(TextureVariant variant);
    std::optional<TextureSource> textureSource(const std::shared_ptr<Texture2D>& texture) const;
    std::unique_ptr<Texture2D> loadEnvironmentTexture(const std::string& path);
    EnvironmentHdrSource readEnvironmentSource(const std::string& path);
    std::unique_ptr<Texture2D> loadEnvironmentTexture(const EnvironmentHdrSource& source, const SamplerInfo& sampler);
    IBLCache& iblCache() { return iblCache_; }
    std::shared_ptr<Texture2D> loadEmbeddedTexture2D(const std::string& key, const unsigned char* encodedData, int dataSize, bool useSrgb = false);
    std::shared_ptr<ModelAsset> loadModelAsset(const std::string& path);
    std::shared_ptr<ModelAsset> loadModelAsset(ModelSource source);
    // 显式重读源和依赖。失败时返回空，先前发布的版本与实例仍可用。
    std::shared_ptr<ModelAsset> reimportModelAsset(ModelSource source);
    // 设备线程撤销此身份正在准备的候选，不影响已发布版本。
    void cancelModelImport(ModelSource source);
    // 程序化几何键由调用方保证唯一。缓存共享 CPU 与 GPU 几何，名称和材质仍由各实例指定。
    std::shared_ptr<const MeshAsset> loadProceduralMesh(const std::string& key, const MeshAsset& asset);
    std::shared_ptr<MeshResource> loadMeshResource(const std::string& key, const MeshAsset& meshAsset);
    // 设备线程同步调用。源顶点和索引须与已发布的 BVH、GPU 几何对应且保持只读。
    // 返回独立版本，不改写来源缓存。失败或没有实际修改时返回空。
    std::shared_ptr<const MeshAsset> editMesh(const MeshAsset& source, const std::vector<MeshBasisEdit>& edits);
    // 主线程主动清除仅由缓存持有的模型和图片。实例仍然持有其引用的网格与材质。
    void releaseUnusedModels();
    // 导入缓存的逻辑成本估计，包含 CPU 有效数组、网格上传字节和去重的贴图。只在交付边界计算。
    std::size_t importCacheBytes() const;
    // 在设备线程合并缓存和已移交的导入数据，不等待工作线程或上传围栏。
    void collectMemory(AssetMemorySurvey& survey) const;
    MeshResourceStats getMeshResourceStats() const;
    void logMeshResourceStats() const;
    ShaderLibrary& getShaderLibrary() { return shaderLibrary_; }
    const ShaderLibrary& getShaderLibrary() const { return shaderLibrary_; }

private:
    friend class ModelLoadQueue;
    struct CachedImage {
        std::uint64_t digest;
        std::uint64_t revision;
        std::unordered_map<std::string, std::shared_ptr<Texture2D>> variants;

        std::shared_ptr<Texture2D> find(const std::string& key) const {
            const auto it = variants.find(key);
            return it == variants.end() ? nullptr : it->second;
        }
        // 在候选中合并同版本的已发布变体。不同内容只能由更新的请求整组替换。
        bool reconcile(const CachedImage& published);
    };
    struct Origin {
        std::weak_ptr<Texture2D> texture;
        TextureSource source;
    };
    // 不持有设备对象。旧版本仍被场景或历史引用时也可查询其独立图源。
    std::unordered_map<const Texture2D*, Origin> origins_;
    void remember(const std::shared_ptr<Texture2D>& texture, TextureSource source);
    std::shared_ptr<Texture2D> matchingTexture(const TextureVariant& variant) const;
    std::unique_ptr<TextureUpload> submitImage(const TextureVariant& variant, const ImagePixels<unsigned char>& pixels);
    std::shared_ptr<Texture2D> publishImage(const TextureVariant& variant, std::uint64_t revision,
        std::shared_ptr<Texture2D> texture, bool fileBacked = true);
    std::shared_ptr<Texture2D> uploadImage(const std::string& source, const unsigned char* data, int size, bool srgb, bool fileBacked);
    using TextureCache = std::unordered_map<std::string, CachedImage>;
    struct Upload;
    // 仅在设备所有者线程消费候选，全部上传成功后才对外发布。
    std::shared_ptr<ModelAsset> uploadModel(ModelImport&& imported, std::uint64_t revision);
    std::shared_ptr<ModelAsset> publish(Upload& upload);
    std::shared_ptr<ModelAsset> reuseMatching(const ModelImport& imported, std::uint64_t revision);
    // 模型与独立图片共用设备线程的顺序号，跨模型共享依赖也可比较新旧。
    std::uint64_t nextRevision_ = 0;
    std::unordered_map<std::string, std::uint64_t> revisions_;
    std::shared_ptr<MeshResource> createMeshResource(const std::string& key, const MeshAsset& mesh);
    std::shared_ptr<MeshResource> trackMeshResource(std::unique_ptr<MeshResource> resource);
    void recordMeshUpload(const MeshAsset& mesh);

    RenderContext& renderContext_;
    std::string rootPath_;
    ShaderLibrary shaderLibrary_;
    struct EnvironmentSourceEntry {
        EnvironmentHdrSource source;
        std::filesystem::file_time_type modified;
        std::uintmax_t byteCount = 0;
    };
    std::list<EnvironmentSourceEntry> environmentSources_;
    IBLCache iblCache_;
    // 按图源保存内容版本，变体区分颜色空间和采样设置。大小写或符号链接产生的别名仍分别处理。
    TextureCache textureCache_;
    std::unordered_map<std::string, std::shared_ptr<ModelAsset>> modelCache_;
    // MeshResource 的生命周期由缓存和 Mesh 实例共同持有，多个实例共享 GPU buffer。
    std::unordered_map<std::string, std::shared_ptr<MeshResource>> meshResourceCache_;
    std::unordered_map<std::string, std::shared_ptr<const MeshAsset>> proceduralMeshes_;
    MeshResourceStats meshResourceStats_;
    struct Residency { std::size_t live = 0, retired = 0; };
    std::shared_ptr<Residency> residency_ = std::make_shared<Residency>();
    // 最后构造、最先析构，关闭期间仍可核对修订号并释放设备候选。
    std::unique_ptr<ModelLoadQueue> requests_;
};

NAMESPACE_END
