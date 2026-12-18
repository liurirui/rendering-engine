#include "ProjectDocument.h"
#include "ProjectAnimation.h"
#include "ProjectMeshes.h"
#include "ProjectText.h"
#include <Assets/AssetTypes.h>
#include <Assets/ModelImporter.h>
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <locale>
#include <set>
#include <sstream>
#include <stdexcept>
#ifdef _WIN32
#include <chrono>
#include <thread>
#endif

NAMESPACE_START

namespace {
namespace fs = std::filesystem;
constexpr std::size_t maxBytes = 32 * 1024 * 1024;

std::string field(const std::string& text) {
    return std::to_string(text.size()) + ":" + text;
}

std::string modelUri(const AssetManager& assets, const std::string& path) {
    const auto relative = fs::path(path).lexically_relative(assets.resolvePath("."));
    if (relative.empty() || *relative.begin() == "..") return path;
    return relative.generic_string();
}

bool validInstanceId(std::string_view id) {
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

bool validInstance(const AssetManager& assets, const std::string& id, const std::string& uri) {
    if (!validInstanceId(id) ||
        uri.empty() || uri.find_first_of("\n\r") != std::string::npos || uri.find(char(0)) != std::string::npos)
        return false;
    const fs::path path(uri);
    if (!path.is_absolute() && (path.has_root_path() || uri.find(':') != std::string::npos ||
        *path.lexically_normal().begin() == "..")) return false;
    return modelUri(assets, assets.resolvePath(uri)) == uri;
}

// 调用方以 ate 打开。即使只探测预设，也先按整个文件的长度拒绝空文件和超限输入。
std::streamoff checkedProjectSize(std::ifstream& in) {
    const std::streamoff length = in.tellg();
    if (length <= 0 || length > static_cast<std::streamoff>(maxBytes) || !in.seekg(0)) return 0;
    return length;
}

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    const auto length = checkedProjectSize(in);
    if (!length) return {};
    std::string bytes(static_cast<size_t>(length), '\0');
    if (!in.read(bytes.data(), length)) return {};
    return bytes;
}

struct ProjectHeader {
    std::string preset;
    bool withMeshes = false;
    bool withLighting = false;
    bool withNodes = false;
};

std::optional<ProjectHeader> readHeader(std::istream& in) {
    std::string magic;
    ProjectHeader header;
    if (!(in >> magic >> std::ws) || in.peek() != '"' || !(in >> std::quoted(header.preset)) ||
        !project_text::validId(header.preset)) return {};
    header.withNodes = magic == "render-project-v4";
    header.withLighting = header.withNodes || magic == "render-project-v3";
    if (header.withLighting || magic == "render-project-v2") header.withMeshes = true;
    else if (magic != "render-project-v1") return {};
    return header;
}

struct TemporaryFile {
    fs::path path;

    bool replace(const fs::path& destination) {
        std::error_code error;
        fs::rename(path, destination, error);
#ifdef _WIN32
        // 目标文件短暂禁止删除共享时，Windows 也可能报告拒绝访问。
        // 只重试同目录的原子替换，不删除旧档。持续占用或权限不足仍由调用方报告保存失败。
        for (int delay : {1, 4, 12, 24}) {
            if (error != std::errc::permission_denied && error != std::errc::device_or_resource_busy) break;
            std::error_code statusError;
            if (!fs::is_regular_file(destination, statusError)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(delay));
            fs::rename(path, destination, error);
        }
#endif
        if (error) return false;
        path.clear();
        return true;
    }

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

void ProjectDocument::noteNodeEdit(const SceneNode& node, const NodeEditState& previous) {
    const NodeEditState current(node);
    if (scene_.findNode(node.getId()) == &node) trackUnstored(unstoredNodes_, node.getId(), previous, current);
}

void ProjectDocument::trackUnstored(UnstoredNodes& values, SceneNode::Id id,
    const NodeEditState& previous, const NodeEditState& current) {
    // 从最近的保存点或载入点起比较，恢复整个节点后消除变换脏标记。
    if (current == previous) return;
    const auto entry = values.try_emplace(id, previous).first;
    if (entry->second == current) values.erase(entry);
}

ProjectDocument::ProjectDocument(Scene& scene, AssetManager& assets, std::string preset, std::optional<PresetModel> initialModel)
    : scene_(scene), assets_(assets), preset_(std::move(preset)),
      presetNodes_(ProjectNodes::preset(scene)), lighting_(scene, history_, effects_) {
    for (const auto& root : scene.getRootChildren()) presetRoots_.push_back(root->getId());
    // 预设按唯一节点名和原始槽号配对。共享同一材质时用最小的持久槽键标识，避免依赖显示顺序。
    struct PresetSlot {
        const SceneNode* node;
        const Mesh* mesh;
    };
    std::map<std::string, PresetSlot> slots;
    for (auto* node : scene.getMeshNodes()) {
        for (const auto& entry : node->getMeshes()) {
            const auto id = "preset/" + field(node->GetName()) + "/" + std::to_string(entry->slotId());
            if (entry->sourceModel || node->GetName().empty() ||
                !slots.emplace(id, PresetSlot{node, entry.get()}).second) valid_ = false;
        }
    }
    std::map<const MaterialAsset*, std::string> originals;
    for (const auto& [id, slot] : slots) {
        const auto asset = slot.mesh->originalMaterialAsset();
        const auto& key = originals.emplace(asset.get(), id).first->second;
        if (!asset || !builtins_.bind(MeshTarget::capture(scene, *slot.node, *slot.mesh),
            *slot.mesh, id, key, asset->material)) valid_ = false;
    }
    if (initialModel) {
        if (!initialModel->asset || !attachModel(*initialModel->asset, std::move(initialModel->persistentId)))
            throw std::invalid_argument("Could not attach the preset model.");
        modelInstancesModified_ = false;
    }
}

ProjectMeshSlots ProjectDocument::meshSlots(const ProjectMaterials& section) const {
    std::size_t count = 0;
    for (const auto* node : scene_.getMeshNodes()) count += node->getMeshes().size();
    if (count != section.slots_.size()) throw std::invalid_argument("Project mesh slot count changed");
    ProjectMeshSlots result;
    for (const auto& [id, slot] : section.slots_) result.emplace(id, slot.target);
    return result;
}

bool ProjectDocument::attachModel(const ModelAsset& model) {
    return !previewing() && attachModel(model, newPersistentId());
}

SceneNode::Id ProjectDocument::modelInstanceNode(std::string_view persistentId) const {
    const auto found = std::find_if(instances_.begin(), instances_.end(), [persistentId](const Instance& instance) {
        return instance.id == persistentId;
    });
    return found != instances_.end() ? found->root : SceneNode::Id{};
}

bool ProjectDocument::publishInstance(const Instance& instance, std::unique_ptr<SceneNode>& node) {
    if (instance.nodes.empty()) {
        status_ = "Invalid model node path. Check node names and hierarchy depth.";
        return false;
    }
    if (!node || instances_.size() >= maxInstances || !validInstanceId(instance.id) || modelInstanceNode(instance.id))
        return false;
    instances_.push_back(instance);
    try {
        if (scene_.attach(std::move(node))) {
            scene_.notifyMeshEdit();
            return true;
        }
    } catch (...) {
        instances_.pop_back();
        throw;
    }
    instances_.pop_back();
    return false;
}

namespace {
ModelSource modelSource(const ModelAsset& model, const AssetManager& assets) {
    return {modelUri(assets, model.sourcePath), model.version.assetId, model.version.options};
}
}

bool ProjectDocument::attachModel(const ModelAsset& model, std::string id) {
    auto node = Scene::instantiateModel(model);
    if (!node || !publishInstance({std::move(id), modelSource(model, assets_), *node}, node))
        return false;
    modelInstancesModified_ = true;
    return true;
}

SceneNode::Id ProjectDocument::addModel(const ModelAsset& model) {
    auto root = Scene::instantiateModel(model);
    if (!root) return 0;
    Instance entry{newPersistentId(), modelSource(model, assets_), *root};
    return insertObject(std::move(root), {entry});
}

Mesh* AssetDrag::Slot::resolve(Scene& scene) const {
    auto* mesh = target.resolve(scene);
    return mesh && mesh->materialBindingRevision() == revision ? mesh : nullptr;
}

std::optional<AssetDrag> AssetDrag::capture(const Scene& scene, const Mesh& source,
    AssetKind kind, const Mesh* destination) {
    const auto from = MaterialTarget::capture(scene, source, MaterialScope::Instance);
    if (!from || (kind != AssetKind::Model && kind != AssetKind::Material) ||
        (kind == AssetKind::Model && !source.sourceModel)) return {};
    AssetDrag drag({*from, source.materialBindingRevision()}, kind);
    drag.model_ = source.sourceModel;
    if (destination && kind == AssetKind::Material) {
        const auto to = MaterialTarget::capture(scene, *destination, MaterialScope::Instance);
        if (!to) return {};
        drag.destination_ = Slot{*to, destination->materialBindingRevision()};
    }
    return drag;
}

ProjectDocument::Drop ProjectDocument::dropAsset(const AssetDrag& drag, Mesh* destination) {
    using Result = AssetDropResult;
    if (previewing()) return {Result::Rejected};
    const auto* source = drag.source_.resolve(scene_);
    if (!source) return {Result::Expired};
    if (drag.kind() == AssetKind::Material) {
        if (!destination) return {Result::WrongKind};
        if (!drag.destination_ || drag.destination_->resolve(scene_) != destination) return {Result::Expired};
        auto material = source->effectiveMaterialAsset();
        if (material == destination->effectiveMaterialAsset()) return {Result::Unchanged};
        return {setMeshMaterial(history_, scene_, *destination, std::move(material)) ? Result::Applied : Result::Rejected};
    }
    if (destination) return {Result::WrongKind};
    const auto model = drag.model_.lock();
    if (!model || source->sourceModel != model) return {Result::Expired};
    const auto id = addModel(*model);
    return {id ? Result::Applied : Result::Rejected, id};
}

ProjectNodes ProjectDocument::nodeTable(const std::vector<Instance>& instances) const {
    ProjectNodes nodes;
    nodes.bind(scene_, presetNodes_);
    for (const auto& instance : instances) nodes.bind(scene_, instance.nodes);
    // 网格表无法发现没有几何的游离对象。显式拒绝未登记节点，避免界面显示保存成功却丢失它们。
    const auto verify = [&](auto&& self, const SceneNode& node) -> void {
        project_text::check(nodes.contains(node.getId()) || lighting_.owns(node.getId()));
        for (const auto& child : node.getChildren()) self(self, *child);
    };
    for (const auto& root : scene_.getRootChildren()) verify(verify, *root);
    return nodes;
}

bool ProjectDocument::bindModel(ProjectMaterials& section, const Instance& instance) const {
    auto* root = scene_.findNode(instance.root);
    if (!root) return false;
    auto sourceInfo = instance.source;
    sourceInfo.path = assets_.resolvePath(sourceInfo.path);
    const auto expected = sourceInfo.key();
    const auto published = assets_.loadModelAsset(sourceInfo);
    if (!published || !published->root || published->sourcePath != sourceInfo.path) return false;
    const auto identity = sourceInfo.id.empty() ? "uri/" + field(instance.source.path) : "id/" + field(sourceInfo.id);
    const auto modelKey = identity + (sourceInfo.options.flipUVs ? "/flip/" : "/native/");
    bool found = false;
    const auto revision = published->version.projectSourceVersion + std::to_string(published->version.content);
    // 具名子资源去掉模型前缀。遇到歧义项才为该类资源建立索引，多个条目共享对象时沿用首个位置。
    std::map<const MeshAsset*, std::size_t> meshIndices;
    std::map<const MaterialAsset*, std::size_t> materialIndices;
    const auto subresource = [&](const auto& items, auto& indices, const auto& item, const std::string& key) {
        if (!key.empty() && key.compare(0, expected.size(), expected) == 0) return key.substr(expected.size());
        if (indices.empty()) {
            for (std::size_t i = 0; i < items.size(); ++i) indices.emplace(items[i].get(), i);
        }
        const auto pos = indices.find(item.get());
        if (pos == indices.end()) throw std::invalid_argument("Missing model subresource");
        return "revision/" + revision + "/" + std::to_string(pos->second);
    };
    // 按登记时的来源前序找回节点。工作台改父、挂入其他实例都不能重编号来源槽。
    std::size_t cursor = 0;
    const auto visit = [&](auto&& self, const SceneNode& node, const ModelNodeAsset& original,
        const std::string& object, bool ambiguous) -> bool {
        if (cursor >= instance.nodes.size() || node.getId() != instance.nodes[cursor++].runtime ||
            node.GetName() != original.name || node.getMeshes().size() != original.meshIndices.size()) return false;
        ambiguous = ambiguous || original.generatedName || original.name.empty();
        for (const auto& entry : node.getMeshes()) {
            auto& mesh = *entry;
            // 两版文件都按实例化时的原始槽号定位。重排不改此键，删除后补位不能冒充原槽。
            const auto i = mesh.slotId();
            if (i >= original.meshIndices.size()) return false;
            const auto& source = mesh.source;
            const auto& model = mesh.sourceModel;
            const auto asset = mesh.originalMaterialAsset();
            const auto index = original.meshIndices[i];
            if (index >= published->meshes.size() || source != published->meshes[index] ||
                model != published || model->version.key != expected || !source || !asset ||
                source->material != asset || !asset->imported) return false;

            const auto geometry = subresource(model->meshes, meshIndices, source, source->meshKey);
            const auto material = subresource(model->materials, materialIndices, asset, source->materialKey);
            const auto guard = ambiguous ? "/revision/" + revision : "";
            const auto slot = object + guard + "/" + std::to_string(i) + "/" + field(geometry);
            const auto shared = "source/" + modelKey + field(material);
            if (!section.bind(MeshTarget::capture(scene_, node, mesh), mesh, slot, shared, *asset->imported))
                return false;
            found = true;
        }
        std::map<std::string, size_t> occurrences;
        for (const auto& child : original.children) {
            if (!child) return false;
            ++occurrences[child->name];
        }
        for (size_t i = 0; i < original.children.size(); ++i) {
            if (cursor >= instance.nodes.size()) return false;
            const auto& sourceChild = *original.children[i];
            auto* child = scene_.findNode(instance.nodes[cursor].runtime);
            const auto key = object + "/" + std::to_string(i) + "/" + field(sourceChild.name);
            if (!child || !self(self, *child, sourceChild, key,
                ambiguous || occurrences[sourceChild.name] > 1)) return false;
        }
        return true;
    };
    return visit(visit, *root, *published->root, "instance/" + instance.id + "/" + field(root->GetName()), false) && found && cursor == instance.nodes.size();
}

bool ProjectDocument::read(const std::string& bytes, bool validateOnly) {
    std::istringstream in(bytes);
    in.imbue(std::locale::classic());
    const auto header = readHeader(in);
    if (!header || header->preset != preset_) return false;
    const auto count = project_text::number(in);
    if (count > maxInstances) return false;
    const bool withMeshes = header->withMeshes;
    const std::string failure = validateOnly ? "Save failed. " : "Open failed. ";
    status_ = failure + "Check model instances and registered slots.";
    const auto revision = scene_.meshEditRevision();
    const bool rebuild = !validateOnly && instances_.empty();
    if (!rebuild && count != instances_.size()) return false;
    Attachments rollback{scene_};
    rollback.added.reserve(count);
    auto candidate = instances_;
    // 只有空场景重建时才会追加实例，此时直接使用刚挂接的项。已有实例按持久 ID 匹配，允许文件重排。
    std::map<std::string_view, const Instance*> existing;
    for (const auto& item : candidate) existing.emplace(item.id, &item);
    const auto registered = [&](const std::string& id) -> const Instance* {
        if (rebuild) return &candidate.back();
        const auto it = existing.find(id);
        return it == existing.end() ? nullptr : it->second;
    };
    ProjectMaterials section = builtins_;
    std::set<std::string> ids;
    std::map<std::string, std::string> verified;
    for (size_t i = 0; i < count; ++i) {
        std::string id;
        ModelSource source;
        if (!(in >> id)) return false;
        if (header->withNodes && id == "group") {
            if (!(in >> id) || !validInstanceId(id) || !ids.insert(id).second) return false;
            const auto name = project_text::quotedId(in);
            if (rebuild) {
                auto root = std::make_unique<SceneNode>(name);
                const auto runtime = root->getId();
                if (!scene_.attach(std::move(root))) return false;
                rollback.added.push_back(runtime);
                candidate.emplace_back(id, ModelSource{}, *scene_.findNode(runtime));
                candidate.back().group = name;
            }
            const auto* item = registered(id);
            if (!item || item->group != name) return false;
            continue;
        }
        source.path = project_text::quotedId(in);
        in >> std::ws;
        if (in.peek() != '"' || !(in >> std::quoted(source.id))) return false;
        const auto flip = project_text::number<unsigned>(in);
        if (flip > 1 || !validInstance(assets_, id, source.path) || !ids.insert(id).second ||
            source.id.find_first_of("\r\n") != std::string::npos || source.id.find(char(0)) != std::string::npos)
            return false;
        source.options.flipUVs = flip != 0;
        auto resolved = source;
        resolved.path = assets_.resolvePath(source.path);
        // 空白场景每个图源显式读一次，避免失败重试命中上次临时挂接的版本。
        // 已登记实例不自动换版，源文件已变时保留现场，等待显式重导或从空白预设打开。
        const auto [entry, first] = verified.emplace(resolved.key(), resolved.path);
        if (entry->second != resolved.path) return false;
        if (first) {
            std::error_code error;
            if (fs::status(resolved.path, error).type() == fs::file_type::not_found) {
                missingAsset_ = MissingAsset{MissingAsset::Kind::Model, source.path};
                status_ = failure + "Missing model source. Restore the original file and retry.";
                return false;
            }
        }
        if (first && !rebuild) {
            auto current = importModelAsset(resolved);
            auto published = assets_.loadModelAsset(resolved);
            if (!current || !published) {
                status_ = failure + "Cannot load model source at " + source.path + ".";
                return false;
            }
            if (current->model->version.content != published->version.content) {
                status_ = failure + "Model source changed at " + source.path + ". Restore the original file or reimport.";
                return false;
            }
        }
        if (rebuild) {
            auto model = first ? assets_.reimportModelAsset(resolved) : assets_.loadModelAsset(resolved);
            if (!model) {
                status_ = failure + "Cannot load model source at " + source.path + ".";
                return false;
            }
            auto root = Scene::instantiateModel(*model);
            if (!root) return false;
            const auto runtimeId = root->getId();
            if (!scene_.attach(std::move(root))) return false;
            rollback.added.push_back(runtimeId);
            candidate.emplace_back(id, source, *scene_.findNode(runtimeId));
        }
        const auto* item = registered(id);
        if (!item || item->source.path != source.path || item->source.id != source.id ||
            item->source.options.flipUVs != source.options.flipUVs || !bindModel(section, *item)) return false;
    }
    status_ = failure + "Check light and fog nodes.";
    auto lighting = lighting_.read(in, header->withLighting);
    status_ = failure + "Check node identities, source transforms and editable values.";
    auto nodes = nodeTable(candidate);
    nodes.read(in, header->withNodes);
    status_ = failure + "Check node hierarchy and animation bindings.";
    auto order = nodes.readHierarchy(in, header->withNodes, lighting_.keys(&lighting));
    if (!header->withNodes) {
        // 旧版预设灯与普通节点交错。按构造时的顺序合并后再追加实例和独立灯。
        std::map<SceneNode::Id, std::size_t> rank;
        for (std::size_t i = 0; i < presetRoots_.size(); ++i) rank.emplace(presetRoots_[i], i);
        const auto priority = [&](const Scene::Link& link) {
            const auto it = rank.find(link.node);
            return it == rank.end() ? presetRoots_.size() : it->second;
        };
        std::stable_sort(order.begin(), order.end(),
            [&](const auto& a, const auto& b) { return priority(a) < priority(b); });
    }
    status_ = failure + "Check animation bindings and playback state.";
    ProjectAnimation animation;
    for (const auto& item : candidate) animation.bind(scene_, item.id, item.root);
    animation.read(in, scene_, header->withNodes);
    status_ = failure + "Check saved cameras and active view.";
    auto cameras = cameras_.read(in, header->withNodes);
    status_ = failure + "Check effect settings and volumes.";
    auto effects = effects_.read(in, header->withNodes);
    ProjectMeshes meshes;
    if (withMeshes) {
        status_ = failure + "Check registered mesh slots.";
        if (!meshes.read(in, scene_, assets_, meshSlots(section), validateOnly)) {
            status_ = failure + meshes.error();
            return false;
        }
    }
    status_ = failure + "Check material bindings and images.";
    ProjectMaterials::Prepared materials;
    const auto format = withMeshes ? ProjectMaterials::Format::WithBindings : ProjectMaterials::Format::Original;
    if (!section.prepare(in, scene_, assets_, format, materials)) {
        if (!materials.missingImage.empty()) {
            missingAsset_ = MissingAsset{MissingAsset::Kind::Image, std::move(materials.missingImage)};
            status_ = failure + "Missing image source. Restore the original file and retry.";
        }
        return false;
    }
    if (revision != scene_.meshEditRevision() || (withMeshes && !meshes.ready(scene_))) {
        status_ = "Mesh sources or edits changed during project validation.";
        return false;
    }
    if (validateOnly) return true;

    // 先完成上传和目标复核，再交换场景引用，成功后才清除旧历史。
    if (!lighting_.publish(lighting, order)) return false;
    nodes.publish();
    animation.publish(scene_);
    cameras_.publish(std::move(cameras));
    effects_.publish(std::move(effects));
    restoredNodeState_ = header->withNodes;
    unstoredNodes_.clear();
    materials.publish();
    if (withMeshes) meshes.publish(scene_);
    scene_.notifyMeshEdit();
    history_.clear();
    history_.markSaved();
    instances_.swap(candidate);
    modelInstancesModified_ = false;
    rollback.added.clear();
    return true;
}

bool ProjectDocument::save(const fs::path& path) try {
    missingAsset_.reset();
    if (previewing()) {
        status_ = "Finish the current edit first.";
        return false;
    }
    status_ = "Save failed. Check scene bindings, source files and destination.";
    if (!valid_ || path.extension() != ".renderproj" || instances_.size() > maxInstances) return false;
    ProjectMaterials section = builtins_;
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "render-project-v4 " << std::quoted(preset_) << ' ' << instances_.size() << '\n';
    for (const auto& item : instances_) {
        if (!item.group.empty()) {
            auto* node = scene_.findNode(item.root);
            if (!node || node->GetName() != item.group || !node->getMeshes().empty()) return false;
            out << "group " << item.id << ' ' << std::quoted(item.group) << '\n';
            continue;
        }
        if (!bindModel(section, item)) return false;
        out << item.id << ' ' << std::quoted(item.source.path) << ' ' << std::quoted(item.source.id)
            << ' ' << item.source.options.flipUVs << '\n';
    }
    lighting_.write(out);
    nodeTable(instances_).write(out, scene_, lighting_.keys());
    ProjectAnimation animation;
    for (const auto& item : instances_) animation.bind(scene_, item.id, item.root);
    animation.write(out, scene_);
    cameras_.write(out);
    effects_.write(out);
    if (!ProjectMeshes::write(out, scene_, meshSlots(section)) ||
        !section.write(out, scene_, assets_, ProjectMaterials::Format::WithBindings) ||
        out.tellp() > static_cast<std::streamoff>(maxBytes)) return false;
    TemporaryFile temp{path.parent_path() / (newPersistentId() + ".tmp")};
    const auto bytes = out.str();
    status_ = "Save failed. Could not write and verify a temporary file.";
    std::ofstream file(temp.path, std::ios::binary);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.close();
    if (!file) return false;
    const auto saved = readFile(temp.path);
    if (saved != bytes || !read(saved, true)) return false;
    status_ = "Save failed. Could not replace the project file.";
    if (!temp.replace(path)) return false;
    unstoredNodes_.clear();
    history_.markSaved();
    modelInstancesModified_ = false;
    status_ = "Project saved";
    return true;
} catch (const std::exception&) {
    return false;
}

bool ProjectDocument::open(const fs::path& path) try {
    missingAsset_.reset();
    status_ = "Open failed. Check preset, model instances and referenced files.";
    if (!valid_ || previewing() || path.extension() != ".renderproj" || !read(readFile(path), false)) return false;
    status_ = "Project opened";
    return true;
} catch (const std::exception&) {
    return false;
}

std::optional<std::string> ProjectDocument::filePreset(const fs::path& path) try {
    if (path.extension() != ".renderproj") return {};
    // 预设只用于选择候选场景。正文留给 open 一次读完，届时仍须复核文件头及全部绑定。
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!checkedProjectSize(input)) return {};
    input.imbue(std::locale::classic());
    const auto header = readHeader(input);
    if (!header || input.bad()) return {};
    return header->preset;
} catch (const std::exception&) {
    return {};
}

NAMESPACE_END
