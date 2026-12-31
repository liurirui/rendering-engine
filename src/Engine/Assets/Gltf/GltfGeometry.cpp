#include "GltfAccessor.h"
#include <Base/Logger.h>
#include <set>
#include <tuple>

NAMESPACE_START

using namespace gltf;

namespace gltf {
std::optional<InfluenceKey> influenceKey(View rawName) {
    const auto name = jsonString("\"" + std::string(rawName) + "\"");
    View suffix = name;
    const bool joints = removeKeyPrefix(suffix, "JOINTS_");
    if (!joints) {
        suffix = name;
        if (!removeKeyPrefix(suffix, "WEIGHTS_")) return {};
    }
    check(!suffix.empty() && (suffix.size() == 1 || suffix.front() != '0'), "Invalid glTF influence set number");
    return InfluenceKey{sourceIndex(suffix, (std::numeric_limits<std::size_t>::max)()), joints};
}
}

namespace {
struct GltfJointSet {
    std::optional<std::size_t> joints;
    std::optional<std::size_t> weights;
};

std::map<std::size_t, GltfJointSet> readJointSets(View primitive) {
    Cursor cursor(field(primitive, "attributes"));
    check(cursor.consume('{'));
    std::map<std::size_t, GltfJointSet> sets;
    if (cursor.consume('}')) return sets;
    do {
        const auto key = influenceKey(cursor.quoted());
        check(cursor.consume(':'));
        const auto value = cursor.value();
        if (!key) continue;
        auto& set = sets[key->ordinal];
        auto& accessor = key->joints ? set.joints : set.weights;
        check(!accessor, "Duplicate glTF joint or weight accessor");
        accessor = sourceIndex(value, (std::numeric_limits<std::size_t>::max)());
    } while (cursor.consume(','));
    check(cursor.consume('}'));
    return sets;
}

std::vector<MeshJoint> readSkinPalette(GltfAccessorReader& reader, View skin, const std::vector<const ModelNodeAsset*>& activeNodes) {
    const auto joints = array(field(skin, "joints"));
    check(!joints.empty() && joints.size() <= std::size_t((std::numeric_limits<std::uint16_t>::max)()) + 1,
        "glTF skin joint count exceeds UInt16 vertex attributes or is empty");
    const auto inverseBinds = reader.readInverseBinds(skin, joints.size());
    std::set<ModelNodeIndex> used;
    std::vector<MeshJoint> palette;
    palette.reserve(joints.size());
    for (std::size_t i = 0; i < joints.size(); ++i) {
        const auto* node = activeNodes[sourceIndex(joints[i], activeNodes.size())];
        check(node && used.insert(node->index).second, "Missing or repeated joint in a glTF skin");
        palette.push_back({node->index, inverseBinds[i]});
    }
    return palette;
}
}

bool GltfInput::readMeshSettings(ModelAsset& model) const {
    if (!hasMeshSettings) return true;
    try {
        // Assimp 按首次引用重排网格。通过源节点和挂接顺序匹配图元，共享网格只追加一次。
        std::vector<View> imported(model.meshes.size());
        for (const auto& node : model.nodes) {
            if (!node->gltfNodeIndex) continue;
            const auto source = sourceNodes.at(*node->gltfNodeIndex).meshIndex;
            if (!source) continue;
            const auto primitives = array(field(sourceMeshes[*source], "primitives"));
            check(primitives.size() == node->meshIndices.size(), "Cannot match glTF mesh settings");
            for (std::size_t i = 0; i < primitives.size(); ++i) {
                const auto index = node->meshIndices[i];
                check(index < model.meshes.size());
                if (!imported[index].empty()) {
                    check(imported[index].data() == primitives[i].data(), "Conflicting glTF mesh settings");
                    continue;
                }
                imported[index] = primitives[i];
                const auto extras = field(primitives[i], "extras");
                if (extras.empty() || extras.front() != '{') continue;
                const auto settings = field(extras, "renderEngine");
                if (settings.empty()) continue;
                auto& mesh = *model.meshes[index];
                // glTF 只为整个 mesh 命名，多材质图元可另给稳定的子资源名。
                if (const auto name = field(settings, "name"); !name.empty()) mesh.name = jsonString(name);
                if (const auto bend = field(settings, "windBend"); !bend.empty()) {
                    mesh.windBend = number(bend);
                    check(mesh.windBend >= 0.f && std::isfinite(mesh.windBend));
                }
                if (const auto cast = field(settings, "castShadows"); !cast.empty()) {
                    check(cast == "true" || cast == "false");
                    mesh.castShadows = cast == "true";
                }
                const auto levels = array(field(settings, "lods"));
                if (levels.empty()) continue;
                // 各级只替换索引，蒙皮继续使用原顶点的关节和权重。未提供表情误差，不能自动简化 morph。
                check((!mesh.deformation || mesh.deformation->morphTargets.empty()) &&
                    mesh.material && mesh.indices.size() <= UINT32_MAX);
                MeshPrimitive part{"surface", "surface"};
                MeshLevel first;
                first.range.indexCount = static_cast<std::uint32_t>(mesh.indices.size());
                part.levels.push_back(first);
                for (const auto level : levels) accessors_->appendLod(level, mesh, part);
                mesh.materials.emplace(part.materialSlot, mesh.material);
                mesh.primitives.push_back(std::move(part));
            }
        }
        return true;
    } catch (const std::invalid_argument& error) {
        Logger::Error("Cannot import glTF mesh settings. path=" + model.sourcePath + ", reason=" + error.what());
        return false;
    }
}

bool GltfInput::readSkins(const ModelAsset& model, const std::vector<std::size_t>& vertexCounts,
    std::vector<GltfMeshSkin>& skins) const {
    skins.resize(vertexCounts.size());
    if (std::none_of(sourceNodes.begin(), sourceNodes.end(), [](const auto& node) { return bool(node.skinIndex); })) return true;
    try {
        const auto sourceSkins = array(field(accessors_->json(), "skins"));
        const auto activeNodes = indexedGltfNodes(model, sourceNodes.size());
        auto& reader = *accessors_;
        std::vector<std::vector<MeshJoint>> palettes(sourceSkins.size());
        using Attachment = std::tuple<std::size_t, std::size_t, std::optional<std::size_t>>;
        std::map<std::size_t, Attachment> attachments;
        for (const auto& node : model.nodes) {
            if (!node->gltfNodeIndex) continue;
            const auto& source = sourceNodes[*node->gltfNodeIndex];
            check(!source.skinIndex || bool(source.meshIndex), "glTF skin has no mesh attachment");
            if (!source.meshIndex) continue;
            const auto primitives = array(field(sourceMeshes[*source.meshIndex], "primitives"));
            check(node->meshIndices.size() == primitives.size(), "Cannot match glTF skin primitives to imported meshes");
            for (std::size_t i = 0; i < primitives.size(); ++i) {
                const auto index = node->meshIndices[i];
                check(index < skins.size());
                const Attachment sourceAttachment{*source.meshIndex, i, source.skinIndex};
                const auto [entry, inserted] = attachments.emplace(index, sourceAttachment);
                if (entry->second != sourceAttachment)
                    throw std::invalid_argument("Conflicting glTF skin attachments for imported mesh at " + node->sourceNodePath);
                if (!inserted || !source.skinIndex) continue;

                const auto skinIndex = *source.skinIndex;
                auto& palette = palettes.at(skinIndex);
                if (palette.empty()) palette = readSkinPalette(reader, sourceSkins[skinIndex], activeNodes);
                auto& skin = skins[index];
                skin.joints = palette;
                const auto sets = readJointSets(primitives[i]);
                check(!sets.empty(), "glTF skinned primitive has no influence sets");
                std::vector<std::vector<JointInfluence>> influences(vertexCounts[index]);
                std::size_t expected = 0;
                for (const auto& [ordinal, set] : sets) {
                    check(ordinal == expected++ && set.joints && set.weights, "Unpaired or non-consecutive glTF influence sets");
                    reader.appendJointSet(*set.joints, *set.weights, influences);
                }
                skin.vertices.reserve(influences.size());
                for (auto& vertexInfluences : influences) {
                    MeshVertex vertex{};
                    packJointInfluences(vertex, vertexInfluences, palette.size());
                    skin.vertices.push_back({vertex.joints, vertex.weights});
                }
            }
        }
        return true;
    } catch (const std::invalid_argument& error) {
        Logger::Error("Cannot import glTF skin. path=" + model.sourcePath + ", reason=" + error.what());
        return false;
    }
}

bool GltfInput::readMorphTargets(const ModelAsset& model, const std::vector<std::size_t>& vertexCounts,
    std::vector<std::vector<MeshMorphTarget>>& targets) const {
    targets.resize(vertexCounts.size());
    if (!hasMorphs) return true;
    try {
        auto& reader = *accessors_;
        std::map<std::size_t, std::pair<std::size_t, std::size_t>> sourcePrimitives;
        for (const auto& node : model.nodes) {
            if (!node->gltfNodeIndex) continue;
            const auto sourceMesh = sourceNodes.at(*node->gltfNodeIndex).meshIndex;
            if (!sourceMesh) continue;
            const auto mesh = sourceMeshes[*sourceMesh];
            const auto primitives = array(field(mesh, "primitives"));
            const auto defaults = array(field(mesh, "weights"));
            check(node->meshIndices.size() == primitives.size());
            for (std::size_t primitive = 0; primitive < primitives.size(); ++primitive) {
                const auto index = node->meshIndices[primitive];
                check(index < targets.size());
                const auto authored = array(field(primitives[primitive], "targets"));
                check(!node->morphWeightOverrides || node->morphWeightOverrides->size() == authored.size());
                const auto source = std::make_pair(*sourceMesh, primitive);
                const auto [found, inserted] = sourcePrimitives.emplace(index, source);
                check(found->second == source);
                if (!inserted) continue;
                check(defaults.empty() || defaults.size() == authored.size());
                for (std::size_t i = 0; i < authored.size(); ++i) {
                    MeshMorphTarget target;
                    target.defaultWeight = defaults.empty() ? 0.f : number(defaults[i]);
                    target.positionDeltas = reader.readMorph(authored[i], "POSITION", vertexCounts[index]);
                    target.normalDeltas = reader.readMorph(authored[i], "NORMAL", vertexCounts[index]);
                    target.tangentDeltas = reader.readMorph(authored[i], "TANGENT", vertexCounts[index]);
                    targets[index].push_back(std::move(target));
                }
            }
        }
        return true;
    } catch (const std::invalid_argument&) {
        Logger::Error("Invalid or unsupported glTF morph accessor or primitive mapping. path=" + model.sourcePath);
        return false;
    }
}

NAMESPACE_END
