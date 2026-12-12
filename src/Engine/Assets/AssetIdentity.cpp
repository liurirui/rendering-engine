#include "AssetIdentity.h"
#include <Base/Logger.h>
#include <assimp/version.h>
#include <algorithm>
#include <filesystem>
#include <iomanip>
#include <random>
#include <set>
#include <sstream>

NAMESPACE_START

namespace {
std::string relativeUri(const std::string& uri) {
    const std::filesystem::path path(uri);
    if (path.has_root_path() || uri.find_first_of("\r\n") != std::string::npos ||
        uri.find('\0') != std::string::npos) return {};
    const auto normalized = path.lexically_normal();
    if (!normalized.has_filename() || normalized == "." || *normalized.begin() == "..") return {};
    // 词法消去前缀后，原本位于中间的盘符可能成为根名称。按清单消费方的方式重新解析。
    const auto result = normalized.generic_string();
    if (std::filesystem::path(result).has_root_path() || result.find(':') != std::string::npos) return {};
    return result;
}

std::string field(const std::string& text) {
    return std::to_string(text.size()) + ":" + text;
}

std::string assimpVersion() {
    return "assimp/" + std::to_string(aiGetVersionMajor()) + "." +
        std::to_string(aiGetVersionMinor()) + "." + std::to_string(aiGetVersionRevision());
}
}

std::string newPersistentId() {
    std::random_device random;
    std::ostringstream id;
    id << std::hex << std::setfill('0');
    for (int i = 0; i < 4; ++i) id << std::setw(8) << random();
    return id.str();
}

AssetId AssetManifest::registerSource(const std::string& uri) {
    const auto path = relativeUri(uri);
    if (path.empty()) return {};
    for (const auto& [id, known] : sources_) if (path == known) return id;
    AssetId id;
    do { id = newPersistentId(); } while (!sources_.emplace(id, path).second);
    return id;
}

bool AssetManifest::relocate(const AssetId& id, const std::string& uri) {
    const auto path = relativeUri(uri);
    auto entry = sources_.find(id);
    if (path.empty() || entry == sources_.end()) return false;
    for (const auto& [other, known] : sources_) if (path == known && other != id) return false;
    entry->second = path;
    return true;
}

std::string AssetManifest::source(const AssetId& id) const {
    const auto entry = sources_.find(id);
    return entry == sources_.end() ? std::string{} : entry->second;
}

bool AssetManifest::save(std::ostream& output) const {
    output << "assets-v1 " << sources_.size() << '\n';
    for (const auto& [id, uri] : sources_) output << id << ' ' << std::quoted(uri) << '\n';
    return bool(output);
}

bool AssetManifest::load(std::istream& input) {
    std::map<AssetId, std::string> entries;
    std::set<std::string> paths;
    std::string magic;
    std::size_t count;
    if (!(input >> magic >> count) || magic != "assets-v1") return false;
    for (std::size_t i = 0; i < count; ++i) {
        std::string id, uri;
        if (!(input >> id >> std::quoted(uri)) || id.size() != 32 ||
            id.find_first_not_of("0123456789abcdef") != std::string::npos) return false;
        auto path = relativeUri(uri);
        if (path.empty() || !paths.insert(path).second || !entries.emplace(id, path).second) return false;
    }
    input >> std::ws;
    if (!input.eof() || input.bad()) return false;
    sources_.swap(entries);
    return true;
}

std::string modelImporterVersion() {
    return assimpVersion() + "/schema3/";
}

std::string staticModelProjectVersion() {
    return assimpVersion() + "/schema2/";
}

std::string deformedModelProjectVersion() {
    return assimpVersion() + "/schema3/";
}

std::string ModelSource::key() const {
    const auto identity = id.empty() ? "path/" + field(std::filesystem::absolute(path).lexically_normal().generic_string())
                                     : "id/" + field(id);
    return modelImporterVersion() + (options.flipUVs ? "flip/" : "native/") + identity;
}

// FNV-1a 只判断缓存内容变化，不作为可信性或签名校验。
std::uint64_t contentDigest(const unsigned char* bytes, std::size_t size) {
    std::uint64_t hash = 14695981039346656037ull;
    for (std::size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * 1099511628211ull;
    return hash;
}

std::uint64_t dependencyDigest(std::vector<SourceDependency>& dependencies) {
    std::sort(dependencies.begin(), dependencies.end(), [](const auto& a, const auto& b) { return a.uri < b.uri; });
    std::string encoded;
    for (const auto& item : dependencies)
        encoded += field(item.uri) + (item.available ? "+" : "-") + field(std::to_string(item.digest));
    return contentDigest({encoded.begin(), encoded.end()});
}

std::vector<std::string> subresourceKeys(const std::string& key, const std::string& kind,
    const std::vector<std::string>& names) {
    std::map<std::string, std::size_t> counts;
    for (const auto& name : names) ++counts[name];
    std::vector<std::string> keys;
    for (const auto& name : names) {
        if (name.empty() || counts[name] != 1) {
            Logger::Warn("Ambiguous model subresource. kind=" + kind + ", name=" + name);
            keys.emplace_back();
        } else keys.push_back(key + "/" + field(kind) + field(name));
    }
    return keys;
}

NAMESPACE_END
