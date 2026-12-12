#include "ProjectDocument.h"
#include <Assets/AssetTypes.h>
#include <Assets/ModelImporter.h>
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>
#include <stdexcept>

NAMESPACE_START

namespace {
namespace fs = std::filesystem;
constexpr std::size_t maxBytes = 32 * 1024 * 1024;
constexpr std::size_t maxInstances = 4096;

std::string field(const std::string& text) {
    return std::to_string(text.size()) + ":" + text;
}

std::string modelUri(const AssetManager& assets, const std::string& path) {
    const auto relative = fs::path(path).lexically_relative(assets.resolvePath("."));
    if (relative.empty() || *relative.begin() == "..") return path;
    return relative.generic_string();
}

bool validInstance(const AssetManager& assets, const std::string& id, const std::string& uri) {
    if (id.size() != 32 || id.find_first_not_of("0123456789abcdef") != std::string::npos ||
        uri.empty() || uri.find_first_of("\n\r") != std::string::npos || uri.find(char(0)) != std::string::npos)
        return false;
    const fs::path path(uri);
    if (!path.is_absolute() && (path.has_root_path() || uri.find(':') != std::string::npos ||
        *path.lexically_normal().begin() == "..")) return false;
    return modelUri(assets, assets.resolvePath(uri)) == uri;
}

std::vector<SceneNode::Id> subtree(const SceneNode& root) {
    std::vector<SceneNode::Id> ids;
    const auto visit = [&](auto&& self, const SceneNode& node) -> void {
        ids.push_back(node.getId());
        for (const auto& child : node.getChildren()) self(self, *child);
    };
    visit(visit, root);
    return ids;
}

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    const std::streamoff length = in.tellg();
    if (length <= 0 || length > static_cast<std::streamoff>(maxBytes)) return {};
    std::string bytes(static_cast<size_t>(length), '\0');
    if (!in.seekg(0).read(bytes.data(), length)) return {};
    return bytes;
}

struct TemporaryFile {
    fs::path path;
    ~TemporaryFile() {
        std::error_code ignored;
        if (!path.empty()) fs::remove(path, ignored);
    }
};

// 从空白预设重开时先临时挂接新实例，以便按真实场景目标完成验证。任一步失败按逆序撤回。
struct Attachments {
    Scene& scene;
    std::vector<SceneNode::Id> added;
    ~Attachments() {
        for (auto it = added.rbegin(); it != added.rend(); ++it)
            if (auto* node = scene.findNode(*it)) scene.detach(node);
    }
};
}

ProjectDocument::ProjectDocument(Scene& scene, AssetManager& assets, std::string preset)
    : scene_(scene), assets_(assets), preset_(std::move(preset)) {
    // 预设由宿主确定性构造，名称只在创建时取一次，作为该预设定义中的对象键。
    for (auto* node : scene.getMeshNodes()) {
        for (const auto& entry : node->getMeshes()) {
            auto& mesh = *entry;
            const auto slot = mesh.slotId();
            const auto asset = mesh.effectiveMaterialAsset();
            const auto id = "preset/" + field(node->GetName()) + "/" + std::to_string(slot);
            if (!asset || mesh.sourceModel || node->GetName().empty() ||
                !builtins_.bind(scene, mesh, id, id, asset->material)) valid_ = false;
        }
    }
}

bool ProjectDocument::attachModel(const ModelAsset& model) {
    auto node = Scene::instantiateModel(model);
    if (!node) return false;
    ModelSource source{modelUri(assets_, model.sourcePath), model.version.assetId, model.version.options};
    instances_.push_back({newPersistentId(), std::move(source), node->getId(), subtree(*node)});
    try {
        if (scene_.attach(std::move(node))) return true;
    } catch (...) {
        instances_.pop_back();
        throw;
    }
    instances_.pop_back();
    return false;
}

bool ProjectDocument::bindModel(ProjectMaterials& section, const Instance& instance) const {
    auto* root = scene_.findNode(instance.root);
    if (!root || subtree(*root) != instance.nodes) return false;
    auto sourceInfo = instance.source;
    sourceInfo.path = assets_.resolvePath(sourceInfo.path);
    const auto expected = sourceInfo.key();
    const auto published = assets_.loadModelAsset(sourceInfo);
    if (!published || !published->root || published->sourcePath != sourceInfo.path) return false;
    const auto identity = sourceInfo.id.empty() ? "uri/" + field(instance.source.path) : "id/" + field(sourceInfo.id);
    const auto modelKey = identity + (sourceInfo.options.flipUVs ? "/flip/" : "/native/");
    bool found = false;
    const auto revision = modelImporterVersion() + std::to_string(published->version.content);
    const auto visit = [&](auto&& self, const SceneNode& node, const ModelNodeAsset& original,
        const std::string& object, bool ambiguous) -> bool {
        // 本版不持久化节点增删、重命名和槽位结构变化。保存前确认原模型能重建同一目标。
        if (node.GetName() != original.name || node.getMeshes().size() != original.meshIndices.size() ||
            node.getChildren().size() != original.children.size()) return false;
        ambiguous = ambiguous || original.generatedName || original.name.empty();
        for (const auto& entry : node.getMeshes()) {
            auto& mesh = *entry;
            // v1 中的原始槽位是实例化顺序。重排不改此键，删除后补位不能冒充原槽。
            const auto i = mesh.slotId();
            if (i >= original.meshIndices.size()) return false;
            const auto& source = mesh.source;
            const auto& model = mesh.sourceModel;
            const auto asset = mesh.effectiveMaterialAsset();
            const auto index = original.meshIndices[i];
            if (index >= published->meshes.size() || source != published->meshes[index] ||
                model != published || model->version.key != expected || !source || !asset ||
                source->material != asset || !asset->imported) return false;

            // 具名子资源去掉含绝对路径的模型前缀。歧义项只能在完全相同的源版本内按索引恢复。
            const auto subresource = [&](const auto& items, const auto& item, const std::string& key) {
                if (!key.empty() && key.compare(0, expected.size(), expected) == 0) return key.substr(expected.size());
                const auto pos = std::find(items.begin(), items.end(), item);
                if (pos == items.end()) throw std::invalid_argument("Missing model subresource");
                return "revision/" + revision + "/" + std::to_string(pos - items.begin());
            };
            const auto geometry = subresource(model->meshes, source, source->meshKey);
            const auto material = subresource(model->materials, asset, source->materialKey);
            const auto guard = ambiguous ? "/revision/" + revision : "";
            const auto slot = object + guard + "/" + std::to_string(i) + "/" + field(geometry);
            const auto shared = "source/" + modelKey + field(material);
            if (!section.bind(scene_, mesh, slot, shared, *asset->imported)) return false;
            found = true;
        }
        const auto& children = node.getChildren();
        std::map<std::string, size_t> occurrences;
        for (const auto& child : children) ++occurrences[child->GetName()];
        for (size_t i = 0; i < children.size(); ++i) {
            const auto key = object + "/" + std::to_string(i) + "/" + field(children[i]->GetName());
            const auto& name = children[i]->GetName();
            if (!original.children[i] || !self(self, *children[i], *original.children[i], key,
                ambiguous || occurrences[name] > 1)) return false;
        }
        return true;
    };
    return visit(visit, *root, *published->root, "instance/" + instance.id + "/" + field(root->GetName()), false) && found;
}

bool ProjectDocument::read(const std::string& bytes, bool validateOnly) {
    std::istringstream in(bytes);
    std::string magic, preset;
    std::size_t count;
    if (!(in >> magic >> std::quoted(preset) >> count) || magic != "render-project-v1" ||
        preset != preset_ || count > maxInstances) return false;
    const bool rebuild = !validateOnly && instances_.empty();
    if (!rebuild && count != instances_.size()) return false;
    Attachments rollback{scene_};
    rollback.added.reserve(count);
    auto candidate = instances_;
    ProjectMaterials section = builtins_;
    std::set<std::string> ids;
    std::map<std::string, std::string> verified;
    for (size_t i = 0; i < count; ++i) {
        std::string id;
        ModelSource source;
        unsigned flip;
        if (!(in >> id >> std::quoted(source.path) >> std::quoted(source.id) >> flip) || flip > 1 ||
            !validInstance(assets_, id, source.path) || !ids.insert(id).second ||
            source.id.find_first_of("\r\n") != std::string::npos || source.id.find(char(0)) != std::string::npos)
            return false;
        source.options.flipUVs = flip != 0;
        auto resolved = source;
        resolved.path = assets_.resolvePath(source.path);
        // 空白场景每个图源显式读一次，避免失败重试命中上次临时挂接的版本。
        // 已登记实例不自动换版，源文件已变时保留现场，等待显式重导或从空白预设打开。
        const auto [entry, first] = verified.emplace(resolved.key(), resolved.path);
        if (entry->second != resolved.path) return false;
        if (first && !rebuild) {
            auto current = importModelAsset(resolved);
            auto published = assets_.loadModelAsset(resolved);
            if (!current || !published || current->model->version.content != published->version.content) return false;
        }
        if (rebuild) {
            auto model = first ? assets_.reimportModelAsset(resolved) : assets_.loadModelAsset(resolved);
            if (!model) return false;
            auto root = Scene::instantiateModel(*model);
            if (!root) return false;
            const auto runtimeId = root->getId();
            if (!scene_.attach(std::move(root))) return false;
            rollback.added.push_back(runtimeId);
            candidate.push_back({id, source, runtimeId, subtree(*scene_.findNode(runtimeId))});
        }
        const auto it = std::find_if(candidate.begin(), candidate.end(), [&](const auto& item) { return item.id == id; });
        if (it == candidate.end() || it->source.path != source.path || it->source.id != source.id ||
            it->source.options.flipUVs != source.options.flipUVs || !bindModel(section, *it)) return false;
    }
    if (validateOnly) return section.validate(in, scene_, assets_);
    if (!section.restore(in, scene_, assets_, history_)) return false;
    instances_.swap(candidate);
    rollback.added.clear();
    return true;
}

bool ProjectDocument::save(const fs::path& path) try {
    status_ = "Save failed. Check scene bindings, source files and destination.";
    if (!valid_ || path.extension() != ".renderproj" || instances_.size() > maxInstances) return false;
    ProjectMaterials section = builtins_;
    std::ostringstream out;
    out << "render-project-v1 " << std::quoted(preset_) << ' ' << instances_.size() << '\n';
    for (const auto& item : instances_) {
        if (!bindModel(section, item)) return false;
        out << item.id << ' ' << std::quoted(item.source.path) << ' ' << std::quoted(item.source.id)
            << ' ' << item.source.options.flipUVs << '\n';
    }
    if (!section.write(out, scene_, assets_) || out.tellp() > static_cast<std::streamoff>(maxBytes)) return false;
    TemporaryFile temp{path.parent_path() / (newPersistentId() + ".tmp")};
    const auto bytes = out.str();
    std::ofstream file(temp.path, std::ios::binary);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.close();
    if (!file) return false;
    const auto saved = readFile(temp.path);
    if (saved != bytes || !read(saved, true)) return false;
    fs::rename(temp.path, path);
    temp.path.clear();
    status_ = "Project saved";
    return true;
} catch (const std::exception&) {
    return false;
}

bool ProjectDocument::open(const fs::path& path) try {
    status_ = "Open failed. Check preset, model instances and referenced files.";
    if (!valid_ || path.extension() != ".renderproj" || !read(readFile(path), false)) return false;
    status_ = "Project opened";
    return true;
} catch (const std::exception&) {
    return false;
}

NAMESPACE_END
