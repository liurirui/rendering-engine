#include "ProjectMeshes.h"
#include "ProjectText.h"
#include <Assets/AssetManager.h>
#include <Assets/AssetTypes.h>
#include <cstring>
#include <iomanip>
#include <istream>
#include <ostream>
#include <set>
#include <stdexcept>
#include <string_view>

NAMESPACE_START

namespace {
constexpr std::size_t maxSlots = 65536;
constexpr std::size_t maxGroups = 4096;

using project_text::check;
using project_text::expect;
using project_text::number;
using project_text::parse;

// 按固定字节序增量计算 FNV-1a。只用于识别来源变化，不读取未启用的属性或结构体填充。
struct Fingerprint {
    std::uint64_t value = 14695981039346656037ull;

    void byte(unsigned char b) { value = (value ^ b) * 1099511628211ull; }
    void integer(std::uint64_t n) {
        for (unsigned i = 0; i < 8; ++i, n >>= 8) byte(static_cast<unsigned char>(n));
    }
    void text(std::string_view s) {
        integer(s.size());
        for (unsigned char c : s) byte(c);
    }
    template<class V>
    void vector(const V& v) {
        for (int i = 0; i < v.length(); ++i) {
            std::uint32_t bits;
            std::memcpy(&bits, &v[i], sizeof(bits));
            integer(bits);
        }
    }
    void range(MeshRange r) {
        integer(r.firstIndex);
        integer(r.indexCount);
    }
};

std::string_view relativeKey(const Mesh& mesh, std::string_view key) {
    if (mesh.sourceModel) {
        const auto& prefix = mesh.sourceModel->version.key;
        if (key.substr(0, prefix.size()) == prefix) key.remove_prefix(prefix.size());
    }
    return key;
}

std::uint64_t geometryDigest(const MeshAsset& asset) {
    Fingerprint hash;
    hash.integer(indexSize(asset.indexType));
    hash.integer(asset.indices.size());
    for (const auto index : asset.indices) hash.integer(index);
    hash.integer(asset.hasNormals);
    hash.integer(asset.hasTexCoords);
    hash.integer(asset.hasTangents);
    hash.integer(asset.hasTexCoords1);
    hash.integer(asset.hasSkin);
    hash.integer(asset.vertices.size());
    for (const auto& vertex : asset.vertices) {
        hash.vector(vertex.position);
        if (asset.hasNormals) hash.vector(vertex.normal);
        if (asset.hasTexCoords) hash.vector(vertex.texCoords);
        if (asset.hasTangents) {
            hash.vector(vertex.tangent);
            hash.vector(vertex.bitangent);
        }
        if (asset.hasTexCoords1) hash.vector(vertex.texCoords1);
        if (asset.hasSkin) {
            for (const auto joint : vertex.joints) hash.integer(joint);
            for (const auto weight : vertex.weights) hash.byte(weight);
        }
    }
    return hash.value;
}

struct Source {
    std::uint64_t fingerprint = 0;
    std::size_t copyBytes = 0;
    std::size_t levelIndices = 0;
    std::set<std::pair<std::uint32_t, std::uint32_t>> surfaces;

    void add(MeshRange range) { surfaces.emplace(range.firstIndex, range.indexCount); }

    void capture(const Mesh& mesh, std::size_t ordinal) {
        const auto& asset = *mesh.source;
        check(asset.basisEdits.empty());
        Fingerprint hash;
        hash.integer(ordinal);
        hash.text(relativeKey(mesh, asset.meshKey));
        hash.text(relativeKey(mesh, asset.materialKey));
        hash.integer(geometryDigest(asset));
        hash.integer(asset.primitives.size());
        copyBytes = sizeof(MeshAsset) + asset.name.size() + asset.meshKey.size() + asset.materialKey.size() +
            asset.vertices.size() * sizeof(MeshVertex) + asset.indices.size() * sizeof(unsigned);
        for (const auto& [id, material] : asset.materials) copyBytes += id.size() + sizeof(material) + sizeof(id);
        for (const auto& part : asset.primitives) {
            hash.text(relativeKey(mesh, part.id));
            hash.text(relativeKey(mesh, part.materialSlot));
            hash.integer(part.levels.size());
            copyBytes += sizeof(part) + part.id.size() + part.materialSlot.size() + part.levels.size() * sizeof(MeshLevel);
            for (const auto& level : part.levels) {
                hash.range(level.range);
                levelIndices += level.range.indexCount;
                add(level.range);
            }
        }
        fingerprint = hash.value;
    }
};

struct Catalog {
    std::map<const MeshAsset*, Source> sources;
    std::map<const Mesh*, std::uint64_t> fingerprints;

    Catalog(Scene& scene, const ProjectMeshSlots& slots) {
        check(slots.size() <= maxSlots);
        std::map<const MeshResource*, std::size_t> direct;
        // 首次出现的次序由持久槽键决定。即使字节相同，来源从共享变为两个副本也必须拒绝。
        for (const auto& [key, target] : slots) {
            auto* mesh = target.resolve(scene);
            check(mesh && !key.empty());
            Fingerprint hash;
            hash.text(key);
            hash.text(relativeKey(*mesh, mesh->primitiveId));
            hash.text(relativeKey(*mesh, mesh->materialSlot));
            hash.integer(bool(mesh->sourceModel));
            if (mesh->sourceModel) {
                const auto& version = mesh->sourceModel->version;
                hash.text(version.projectSourceVersion);
                hash.integer(version.content);
                hash.integer(version.options.flipUVs);
            }
            hash.integer(bool(mesh->source));
            if (mesh->source) {
                check(mesh->matchesGeometryRange() && mesh->resource == mesh->geometryAsset()->resource);
                const auto [entry, inserted] = sources.try_emplace(mesh->source.get());
                auto& source = entry->second;
                if (inserted) source.capture(*mesh, sources.size());
                hash.integer(source.fingerprint);
                if (mesh->primitiveId.empty()) {
                    const auto total = static_cast<std::uint32_t>(mesh->source->indices.size());
                    source.add(mesh->range.value_or(MeshRange{0, total}));
                }
            } else {
                check(!mesh->geometryAsset() && mesh->lod == 0);
                const auto& resource = mesh->resource;
                hash.integer(bool(resource));
                if (resource) {
                    hash.integer(direct.emplace(resource.get(), direct.size() + 1).first->second);
                    hash.integer(resource->vertexCount());
                    hash.integer(resource->indexCount());
                    hash.integer(indexSize(resource->indexType()));
                    for (const auto& attribute : resource->layout().attributes) {
                        hash.integer(attribute.location);
                        hash.integer(attribute.components);
                        hash.integer(static_cast<unsigned>(attribute.format));
                    }
                }
            }
            // 具名段的范围随 LOD 改变，只有手工范围是槽的固定属性。
            if (mesh->primitiveId.empty() && mesh->range) hash.range(*mesh->range);
            check(fingerprints.emplace(mesh, hash.value).second);
        }
    }
};

// 小文件也能引用同一大网格数千次。先同时限制累计副本规模和逐次基底重算量，再申请任何候选。
struct ReplayBudget {
    std::size_t edits = 4096;
    std::size_t bytes = 256 * 1024 * 1024;
    std::size_t elements = 64 * 1024 * 1024;

    void charge(const MeshAsset& asset, const Source& source, std::size_t count) {
        check(count > 0 && count <= edits && source.copyBytes <= bytes);
        // 每组重建包围盒要再遍历各级范围，重叠的 LOD 也分别计费。
        check(source.levelIndices <= elements);
        elements -= source.levelIndices;
        const auto work = asset.vertices.size() + asset.indices.size();
        check(work <= elements / count);
        edits -= count;
        bytes -= source.copyBytes;
        elements -= work * count;
    }
};

struct Group {
    std::shared_ptr<const MeshAsset> source;
    std::shared_ptr<const MeshAsset> version;
    std::vector<MeshBasisEdit> edits;
    // 读取时保留第一个引用槽，发生来源冲突或上传失败时能指明实际目标。
    std::string firstSlot;
};

MeshBasisEdit readEdit(std::istream& in, const Source& source) {
    expect(in, "basis");
    MeshBasisEdit edit;
    edit.surface.firstIndex = number<std::uint32_t>(in);
    edit.surface.indexCount = number<std::uint32_t>(in);
    check(edit.surface.indexCount && source.surfaces.count({edit.surface.firstIndex, edit.surface.indexCount}));
    std::string face;
    check(bool(in >> face));
    if (face != "-") {
        edit.face = parse<std::uint32_t>(face);
        const auto start = edit.surface.firstIndex / 3;
        check(*edit.face >= start && *edit.face - start < edit.surface.indexCount / 3);
    }
    const auto mode = number(in);
    check(mode <= 2);
    edit.mode = static_cast<MeshBasisMode>(mode);
    return edit;
}

void checkLod(const Mesh& mesh, std::size_t lod) {
    if (mesh.primitiveId.empty() || !mesh.source) {
        check(lod == 0);
        return;
    }
    const auto* part = mesh.source->primitive(mesh.primitiveId);
    check(part && part->materialSlot == mesh.materialSlot && lod < part->levels.size() &&
        mesh.source->resource && part->levels[lod].range.valid(mesh.source->resource->indexCount()));
}
}

bool ProjectMeshes::write(std::ostream& out, Scene& scene, const ProjectMeshSlots& slots) try {
    const Catalog catalog(scene, slots);
    std::map<const MeshAsset*, std::size_t> ids;
    std::vector<Group> groups;
    ReplayBudget budget;
    for (const auto& [key, target] : slots) {
        const auto& mesh = *target.resolve(scene);
        checkLod(mesh, mesh.lod);
        const auto& current = mesh.geometryAsset();
        if (current == mesh.source) continue;
        const auto [it, inserted] = ids.emplace(current.get(), groups.size() + 1);
        if (inserted) {
            check(groups.size() < maxGroups);
            budget.charge(*mesh.source, catalog.sources.at(mesh.source.get()), current->basisEdits.size());
            groups.push_back({mesh.source, current, {}, key});
        } else check(groups[it->second - 1].source == mesh.source);
    }
    out << "meshes 1 " << slots.size() << ' ' << groups.size() << '\n';
    for (const auto& [key, target] : slots) {
        const auto* mesh = target.resolve(scene);
        const auto& current = mesh->geometryAsset();
        const auto id = current == mesh->source ? 0 : ids.at(current.get());
        out << "mesh " << std::quoted(key) << ' ' << catalog.fingerprints.at(mesh) << ' '
            << unsigned(mesh->visible) << ' ' << mesh->lod << ' ' << id << '\n';
    }
    for (std::size_t i = 0; i < groups.size(); ++i) {
        const auto& edits = groups[i].version->basisEdits;
        // 即使两个源都有同样的索引范围，也不能把编辑组换绑到另一来源。
        out << "group " << i + 1 << ' ' << edits.size() << ' '
            << catalog.sources.at(groups[i].source.get()).fingerprint << '\n';
        for (const auto& edit : edits) {
            out << "basis " << edit.surface.firstIndex << ' ' << edit.surface.indexCount << ' ';
            if (edit.face) out << *edit.face;
            else out << '-';
            out << ' ' << static_cast<unsigned>(edit.mode) << '\n';
        }
    }
    return bool(out);
} catch (const std::invalid_argument&) {
    return false;
}

bool ProjectMeshes::read(std::istream& in, Scene& scene, AssetManager& assets, const ProjectMeshSlots& slots,
    bool validateOnly) try {
    sceneId_.reset();
    pending_.clear();
    error_.clear();
    const auto fail = [&](std::string message) {
        error_ = std::move(message);
        return false;
    };
    expect(in, "meshes");
    check(number(in) == 1 && number(in) == slots.size());
    const auto count = number(in);
    check(count <= slots.size() && count <= maxGroups);
    const Catalog catalog(scene, slots);
    std::vector<Group> groups(count);
    std::map<const MeshAsset*, std::size_t> savedGroups;
    std::set<std::string> seen;
    std::vector<Pending> candidates;
    candidates.reserve(slots.size());
    for (std::size_t i = 0; i < slots.size(); ++i) {
        expect(in, "mesh");
        const auto key = project_text::quotedId(in);
        check(seen.insert(key).second);
        const auto entry = slots.find(key);
        if (entry == slots.end()) return fail("Mesh source mismatch at " + key + ". Check the preset and model version.");
        auto* mesh = entry->second.resolve(scene);
        if (!mesh || number<std::uint64_t>(in) != catalog.fingerprints.at(mesh))
            return fail("Mesh source mismatch at " + key + ". Restore the original source files.");
        const auto visible = number(in);
        const auto lod = number(in);
        const auto group = number(in);
        check(visible <= 1 && group <= count);
        checkLod(*mesh, lod);
        if (group) {
            auto& editGroup = groups[group - 1];
            check(mesh->source && mesh->source->bvh && mesh->source->resource);
            if (editGroup.source && editGroup.source != mesh->source)
                return fail("Mesh group source mismatch at " + key + ".");
            if (!editGroup.source) editGroup.firstSlot = key;
            editGroup.source = mesh->source;
        }
        if (validateOnly) {
            // 临时文件须准确保存当前分组。两个副本即使编辑记录相同也不能合并。
            const auto& current = mesh->geometryAsset();
            check(mesh->visible == bool(visible) && mesh->lod == lod && bool(group) == (current != mesh->source));
            if (group) {
                auto& saved = groups[group - 1].version;
                check(!saved || saved == current);
                check(savedGroups.emplace(current.get(), group).first->second == group);
                saved = current;
            }
        }
        candidates.push_back({entry->second, mesh->sourceModel, mesh->geometryAsset(), mesh->resource,
            mesh->geometryRevision, mesh->range, mesh->lod, mesh->visible, group, mesh->source, lod, visible != 0});
    }
    ReplayBudget budget;
    for (std::size_t i = 0; i < count; ++i) {
        expect(in, "group");
        const auto id = number(in);
        check(id && id <= count);
        auto& group = groups[id - 1];
        check(group.source && group.edits.empty());
        const auto& source = catalog.sources.at(group.source.get());
        const auto steps = number(in);
        if (number<std::uint64_t>(in) != source.fingerprint)
            return fail("Mesh group source mismatch at " + group.firstSlot + ".");
        budget.charge(*group.source, source, steps);
        for (std::size_t j = 0; j < steps; ++j) group.edits.push_back(readEdit(in, source));
    }
    for (auto& group : groups) {
        if (validateOnly) {
            const auto& recorded = group.version->basisEdits;
            check(recorded.size() == group.edits.size());
            auto candidate = *group.source;
            for (std::size_t i = 0; i < recorded.size(); ++i) {
                const auto& edit = group.edits[i];
                check(edit.surface == recorded[i].surface && edit.face == recorded[i].face && edit.mode == recorded[i].mode);
                check(rebuildMeshBasis(candidate, edit));
            }
        } else {
            group.version = assets.editMesh(*group.source, group.edits);
            if (!group.version)
                return fail("Geometry rebuild or upload failed at " + group.firstSlot + ". Check mesh data and the device log.");
        }
    }
    for (auto& item : candidates)
        if (item.group) item.next = groups[item.group - 1].version;
    pending_.swap(candidates);
    sceneId_ = scene.getInstanceId();
    validateOnly_ = validateOnly;
    return true;
} catch (const std::invalid_argument&) {
    error_ = "Invalid mesh edit, group, LOD or replay size. Check the project file.";
    return false;
}

bool ProjectMeshes::ready(Scene& scene) const {
    if (sceneId_ != scene.getInstanceId()) return false;
    for (const auto& item : pending_) {
        const auto* mesh = item.target.resolve(scene);
        if (!mesh || mesh->sourceModel != item.model || mesh->geometryAsset() != item.before ||
            mesh->resource != item.resource || mesh->geometryRevision != item.revision ||
            mesh->range != item.range || mesh->lod != item.lod || mesh->visible != item.visible) return false;
    }
    return true;
}

void ProjectMeshes::publish(Scene& scene) noexcept {
    if (validateOnly_ || !ready(scene)) return;
    for (const auto& item : pending_) {
        auto* mesh = item.target.resolve(scene);
        mesh->visible = item.nextVisible;
        if (item.next && (item.next != item.before || item.nextLod != item.lod)) {
            mesh->lod = item.nextLod;
            mesh->publishGeometry(item.next);
        }
    }
    sceneId_.reset();
}

NAMESPACE_END
