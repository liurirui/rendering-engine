#pragma once

#include <Base/Constants.h>
#include <cstdint>
#include <iosfwd>
#include <map>
#include <string>
#include <vector>

NAMESPACE_START

// 空 ID 仅用于未纳入项目的路径请求。清单持有相对 URI，项目迁移不改变 ID。
using AssetId = std::string;

// 供清单和文档分配不随文件路径或场景运行时序号变化的持久标识。
std::string newPersistentId();

// 缓存身份包含导入器及其内存数据布局版本。
std::string modelImporterVersion();

// 原静态导入路径的项目来源版本。几何、节点顺序和子资源身份兼容时沿用。
std::string staticModelProjectVersion();
// 带形变或动画的来源保留未合并的顶点编号，使用独立的持久化版本。
std::string deformedModelProjectVersion();

class AssetManifest {
public:
    AssetId registerSource(const std::string& uri);
    // 只移动清单映射，文件操作成功后由宿主调用。复制文件后注册新 URI 即产生新 ID。
    bool relocate(const AssetId& id, const std::string& uri);
    std::string source(const AssetId& id) const;
    bool save(std::ostream& output) const;
    bool load(std::istream& input);
private:
    std::map<AssetId, std::string> sources_;
};

enum class ModelPhase { Queued, Reading, Decoding, WaitingForUpload, InFlight, AwaitingDelivery, Cancelling, Ready, Failed, Cancelled };

struct ModelImportOptions {
    bool flipUVs = true;
};

struct ModelSource {
    std::string path;
    AssetId id;
    ModelImportOptions options;
    // 路径模式须先由 AssetManager 解析成绝对路径。内容版本独立于缓存身份。
    std::string key() const;
};

struct SourceDependency {
    std::string uri;
    std::uint64_t digest;
    bool available;
};

struct ModelVersion {
    std::string key;
    std::uint64_t content = 0;
    std::vector<SourceDependency> dependencies;
    // 与当前版本的网格、材质数组一一对应。空键表示源名缺失或重复，不允许按下标继承编辑。
    std::vector<std::string> meshKeys;
    std::vector<std::string> materialKeys;
    // 供文档重建同一来源。派生键包含导入器版本和路径编码，调用方不应反向解析它。
    AssetId assetId;
    ModelImportOptions options;
    // 用于项目核对来源和歧义槽。由导入路径给出，不随缓存布局单独升级而改变。
    std::string projectSourceVersion;
};

std::uint64_t contentDigest(const unsigned char* bytes, std::size_t size);
inline std::uint64_t contentDigest(const std::vector<unsigned char>& bytes) {
    return contentDigest(bytes.data(), bytes.size());
}
std::uint64_t dependencyDigest(std::vector<SourceDependency>& dependencies);
std::vector<std::string> subresourceKeys(const std::string& modelKey, const std::string& kind,
    const std::vector<std::string>& names);

NAMESPACE_END
