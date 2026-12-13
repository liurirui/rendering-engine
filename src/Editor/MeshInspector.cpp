#include "InspectorLayout.h"
#include "MeshInspector.h"

#include <Assets/AssetTypes.h>
#include <imgui.h>
#include <cmath>
#include <iterator>
#include <unordered_set>

namespace realtimerenderingengine {
namespace {

const char* materialName(const std::shared_ptr<MaterialAsset>& asset) {
    if (!asset) return "None";
    return asset->name.empty() ? "Unnamed material" : asset->name.c_str();
}

std::shared_ptr<MaterialAsset> drawMaterialChoices(const Scene& scene, const Mesh& mesh) {
    const auto current = mesh.effectiveMaterialAsset();
    const auto original = mesh.originalMaterialAsset();
    ImGui::TextWrapped("Material slot  %s", mesh.materialSlot.empty() ? "Default" : mesh.materialSlot.c_str());
    ImGui::TextWrapped("Current  %s", materialName(current));
    ImGui::TextWrapped("Original  %s", materialName(original));
    if (mesh.hasMaterialOverrides()) ImGui::TextDisabled("Instance overrides will be kept");
    if (original && original != current && ImGui::SmallButton("Restore original")) return original;
    if (!ImGui::TreeNodeEx("Replace material", ImGuiTreeNodeFlags_NoTreePushOnOpen)) return {};

    // 逐槽收集当前及原始材质，即使已没有槽使用原材质也能恢复。重名资产按引用区分。
    std::unordered_set<const MaterialAsset*> listed;
    for (const auto* node : scene.getMeshNodes()) {
        for (const auto& slot : node->getMeshes()) {
            for (const auto& asset : {slot->effectiveMaterialAsset(), slot->originalMaterialAsset()}) {
                if (!asset || asset == current || !listed.insert(asset.get()).second) continue;
                ImGui::PushID(asset.get());
                const bool use = ImGui::SmallButton("Use");
                ImGui::PopID();
                ImGui::SameLine();
                ImGui::TextWrapped("%s  (%s, slot %llu)", materialName(asset), node->GetName().c_str(),
                    static_cast<unsigned long long>(slot->slotId()));
                if (use) return asset;
            }
        }
    }
    if (listed.empty()) ImGui::TextDisabled("No other scene materials");
    return {};
}

const char* formatName(VertexFormat format) {
    switch (format) {
    case VertexFormat::Float32: return "Float32";
    case VertexFormat::UInt16: return "UInt16";
    case VertexFormat::UNorm8: return "UNorm8";
    }
    return "Unknown";
}

void drawLayout(const VertexLayout& layout) {
    if (!ImGui::TreeNode("Vertex layout")) return;
    constexpr const char* names[]{"Position", "Normal", "UV0", "Tangent", "Bitangent", "UV1", "Joints", "Weights"};
    ImGui::Text("Stride  %zu bytes", layout.strideBytes);
    for (const auto& field : layout.attributes) {
        const auto* name = field.location < std::size(names) ? names[field.location] : "Custom";
        ImGui::Text("%u  %s  %s x%u  +%zu", field.location, name, formatName(field.format),
            field.components, field.offsetBytes);
    }
    ImGui::TreePop();
}

void drawVector(const char* name, const glm::vec3& v) {
    ImGui::Text("%s  %.4g  %.4g  %.4g", name, v.x, v.y, v.z);
}

void drawFace(const MeshAsset& asset, std::uint32_t face) {
    if (!ImGui::TreeNode("Face vertices")) return;
    for (unsigned j = 0; j < 3; ++j) {
        const auto index = asset.indices[3 * face + j];
        const auto& vertex = asset.vertices[index];
        ImGui::Text("Vertex %u", index);
        drawVector("Position", vertex.position);
        if (asset.hasNormals) drawVector("Normal", vertex.normal);
        if (asset.hasTangents) {
            drawVector("Tangent", vertex.tangent);
            drawVector("Bitangent", vertex.bitangent);
            if (asset.hasNormals) {
                const auto b = glm::cross(glm::dvec3(vertex.normal), glm::dvec3(vertex.tangent));
                const auto sign = glm::dot(b, glm::dvec3(vertex.bitangent));
                const bool valid = std::isfinite(sign) && sign != 0;
                ImGui::Text("Handedness  %s", valid ? (sign < 0 ? "-1" : "+1") : "undefined");
            }
        }
    }
    ImGui::TreePop();
}

void drawFaceSelection(const MeshAsset& asset, MeshRange range, std::optional<std::uint32_t>& face,
    std::string& status) {
    const auto first = range.firstIndex / 3;
    const auto end = first + range.indexCount / 3;
    ImGui::Text("Face IDs  %u to %u", first, end - 1);
    std::uint32_t requested = face.value_or(first);
    const bool choose = ImGui::RadioButton("Select face", face.has_value());
    sameLineIfFits("Whole segment", true);
    if (ImGui::RadioButton("Whole segment", !face)) {
        face.reset();
        status.clear();
    }
    // BVH 的面号不按索引排序。只在切换或输入时查找，默认选该段最小的有效面号。
    const bool entered = face && ImGui::InputScalar("Face ID", ImGuiDataType_U32, &requested, nullptr, nullptr,
        nullptr, ImGuiInputTextFlags_EnterReturnsTrue);
    if ((choose && !face) || entered) {
        std::optional<std::uint32_t> match;
        for (const auto id : asset.bvh->activeFaces()) {
            if (id < first || id >= end || (entered && id != requested)) continue;
            if (!match || id < *match) match = id;
        }
        if (match) {
            face = match;
            status.clear();
        } else status = "Choose a non-degenerate face in this segment.";
    }
    if (face && *face >= first && *face < end) drawFace(asset, *face);
}

} // 匿名命名空间结束

bool MeshInspector::draw(Scene& scene, Mesh& mesh, EditHistory& history, AssetManager& assets,
    std::optional<std::uint32_t>& face) {
    const auto target = MeshTarget::capture(scene, mesh);
    if (!target) return false;
    if (!target_ || !target_->sameTarget(*target)) {
        target_ = target;
        scope_.reset();
        status_.clear();
    }
    bool changed = false;
    const auto publish = [&](bool ok, const char* failure) {
        changed |= ok;
        status_ = ok ? "" : failure;
    };
    ImGui::PushID(&mesh);
    ImGui::TextWrapped("Mesh  %s", mesh.name.empty() ? "Unnamed" : mesh.name.c_str());
    ImGui::TextWrapped("Submesh  %s", mesh.primitiveId.empty() ? "Default" : mesh.primitiveId.c_str());
    bool visible = mesh.visible;
    if (ImGui::Checkbox("Mesh visible", &visible))
        publish(setMeshVisible(history, scene, mesh, visible), "Visibility unchanged.");
    sameLineIfFits("Isolate");
    if (ImGui::SmallButton("Isolate"))
        publish(isolateMesh(history, scene, mesh), "Isolation unchanged.");
    if (auto material = drawMaterialChoices(scene, mesh))
        publish(setMeshMaterial(history, scene, mesh, material), "Material replacement failed.");

    ImGui::Separator();
    const auto& geometry = mesh.geometryAsset();
    const bool ready = mesh.resource && mesh.resource->isValid();
    if (ready || geometry) {
        const auto vertices = ready ? mesh.resource->vertexCount() : geometry->vertices.size();
        const auto indices = ready ? mesh.resource->indexCount() : geometry->indices.size();
        const auto type = ready ? mesh.resource->indexType() : geometry->indexType;
        ImGui::Text("%zu vertices  %zu indices  %s", vertices, indices, type == IndexType::UInt16 ? "UInt16" : "UInt32");
        if (ready) drawLayout(mesh.resource->layout());
        const auto* part = geometry ? geometry->primitive(mesh.primitiveId) : nullptr;
        const auto levels = part ? part->levels.size() : 1;
        ImGui::Text("LOD %zu  (%zu levels)", mesh.lod, levels);
        if (levels > 1) {
            ImGui::BeginDisabled(!ready || !mesh.lod);
            const bool previous = ImGui::SmallButton("Previous LOD");
            ImGui::EndDisabled();
            sameLineIfFits("Next LOD");
            ImGui::BeginDisabled(!ready || mesh.lod + 1 >= levels);
            const bool next = ImGui::SmallButton("Next LOD");
            ImGui::EndDisabled();
            if (previous || next) {
                const bool applied = setMeshLod(history, scene, mesh, previous ? mesh.lod - 1 : mesh.lod + 1);
                if (applied) face.reset();
                publish(applied, "Could not switch LOD.");
            }
        }
        const auto range = mesh.range.value_or(MeshRange{0, static_cast<std::uint32_t>(indices)});
        ImGui::Text("First index %u  Count %u  Faces %u", range.firstIndex, range.indexCount, range.indexCount / 3);
        if (mesh.localBounds.isValid()) {
            drawVector("Local min", mesh.localBounds.min);
            drawVector("Local max", mesh.localBounds.max);
        } else ImGui::TextDisabled("No local bounds");
        if (geometry) {
            ImGui::Text("Degenerate faces  %zu total", geometry->degenerateFaces);
            if (part && mesh.lod < levels) ImGui::Text("In this LOD  %zu", part->levels[mesh.lod].degenerateFaces);
            ImGui::Text("Normals  %s    Tangents  %s", geometry->hasNormals ? "Yes" : "No", geometry->hasTangents ? "Yes" : "No");
        }
        if (geometry && geometry->bvh && mesh.matchesGeometryRange() && range.indexCount) {
            if (geometry->deformation) {
                face.reset();
                ImGui::TextWrapped("Deformed mesh selection uses the current posed bounds.");
            } else {
                drawFaceSelection(*geometry, range, face, status_);
            }
            ImGui::SeparatorText("Recalculate");
            if (ImGui::RadioButton("Copy for this slot", scope_ == MeshEditScope::Instance)) scope_ = MeshEditScope::Instance;
            if (ImGui::RadioButton("Shared geometry", scope_ == MeshEditScope::Shared)) scope_ = MeshEditScope::Shared;
            ImGui::TextWrapped("Shared edits affect %zu objects in this scene, including hidden slots.", meshUserCount(scene, mesh));
            if (!scope_) ImGui::TextDisabled("Choose an edit scope first");
            std::optional<MeshBasisMode> mode;
            ImGui::BeginDisabled(!ready || !scope_);
            if (ImGui::Button("Normals")) mode = MeshBasisMode::Normals;
            sameLineIfFits("Tangents");
            ImGui::BeginDisabled(!geometry->hasNormals || !geometry->hasTexCoords);
            if (ImGui::Button("Tangents")) mode = MeshBasisMode::Tangents;
            ImGui::EndDisabled();
            sameLineIfFits("Both");
            ImGui::BeginDisabled(!geometry->hasTexCoords);
            if (ImGui::Button("Both")) mode = MeshBasisMode::NormalsAndTangents;
            ImGui::EndDisabled();
            ImGui::EndDisabled();
            if (!geometry->hasTexCoords) ImGui::TextDisabled("Tangents require UV0");
            if (mode && scope_) publish(editMeshBasis(history, scene, assets, mesh, *scope_, *mode, face),
                "Geometry unchanged. Check the selection, UVs and device.");
        } else ImGui::TextDisabled("No editable CPU triangles");
    }
    if (!ready) ImGui::TextDisabled("GPU geometry unavailable");
    if (!status_.empty()) ImGui::TextWrapped("%s", status_.c_str());
    ImGui::PopID();
    return changed;
}

} // 命名空间 realtimerenderingengine 结束
