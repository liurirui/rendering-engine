#pragma once

#include "AssetTypes.h"
#include <Base/JobSystem.h>
#include "ImageDecode.h"
#include <unordered_map>

NAMESPACE_START

struct ModelImage {
    // 外部依赖为规范化路径，内嵌图为模型限定的键。编码数据不再借用 Assimp 内存。
    std::string embeddedName;
    EncodedImage embedded;
    std::uint64_t digest = 0;
    ImagePixels<unsigned char> decoded;
};

using TextureSlot = std::shared_ptr<Texture2D> Material::*;
struct ModelTextureBinding {
    std::size_t materialIndex;
    TextureSlot slot;
    std::string source;
    bool srgb;
    SamplerInfo sampler;
    MaterialUV uv;
    bool legacyDiffuse = false;
};

// 仅包含 CPU 数据。绑定按源格式的回退优先级排列，同一图片只解码一次。
struct ModelImport {
    std::shared_ptr<ModelAsset> model = std::make_shared<ModelAsset>();
    std::unordered_map<std::string, ModelImage> images;
    std::vector<ModelTextureBinding> bindings;
};

// 工作线程只写入本次请求的 CPU 结果，complete 发布后移交给设备线程。
struct ModelImportResult {
    CancellationToken cancellation;
    std::atomic<ModelPhase> phase{ModelPhase::Queued};
    std::atomic<bool> complete{false};
    std::unique_ptr<ModelImport> imported;
    std::exception_ptr error;
};

// 每次构造须使用全新的结果存储。生成的任务组独占导入阶段数据，只能提交一次。
JobGroup modelImportJobs(ModelSource source, std::uint64_t generation, JobPriority priority,
    const std::shared_ptr<ModelImportResult>& result);

// 模型及其伴随文件不受单张图片解码器的 int 长度限制。
bool fitsModelSnapshot(std::uintmax_t size);
EncodedImage readModelSnapshot(const std::string& path);

// 解析模型并复制指定压缩图片，不解码其他贴图或创建设备资源。
EncodedImage extractEmbeddedImage(const std::string& path, const std::string& reference, EncodedImage bytes);

// 保留文件上下文供 Assimp 解析伴随文件。失败返回空，缺图在对应图片中保留诊断。
std::unique_ptr<ModelImport> importModelAsset(const ModelSource& source);
inline std::unique_ptr<ModelImport> importModelAsset(const std::string& path) {
    return importModelAsset(ModelSource{path});
}

NAMESPACE_END
