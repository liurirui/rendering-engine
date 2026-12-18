#include "WorkbenchText.h"
#include "InspectorLayout.h"
#include "MeshInspector.h"

#include <Assets/AssetTypes.h>
#include <imgui.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <string_view>
#include <unordered_set>

namespace realtimerenderingengine {
namespace {

const char* materialName(const std::shared_ptr<MaterialAsset>& asset) {
    if (!asset) return uiText("None");
    return asset->name.empty() ? uiText("Unnamed material") : asset->name.c_str();
}

std::shared_ptr<MaterialAsset> drawMaterialChoices(const Scene& scene, const Mesh& mesh) {
    const auto current = mesh.effectiveMaterialAsset();
    const auto original = mesh.originalMaterialAsset();
    ImGui::TextWrapped(uiText("Material slot  %s"), mesh.materialSlot.empty() ? uiText("Default") : mesh.materialSlot.c_str());
    ImGui::TextWrapped(uiText("Current  %s"), materialName(current));
    ImGui::TextWrapped(uiText("Original  %s"), materialName(original));
    if (mesh.hasMaterialOverrides()) ImGui::TextDisabled(uiText("Instance overrides will be kept"));
    if (original && original != current && ImGui::SmallButton(uiText("Restore original"))) return original;
    if (!ImGui::TreeNodeEx(uiText("Replace material"), ImGuiTreeNodeFlags_NoTreePushOnOpen)) return {};

    // 逐槽收集当前及原始材质，即使已没有槽使用原材质也能恢复。重名资产按引用区分。
    std::unordered_set<const MaterialAsset*> listed;
    for (const auto* node : scene.getMeshNodes()) {
        for (const auto& slot : node->getMeshes()) {
            for (const auto& asset : {slot->effectiveMaterialAsset(), slot->originalMaterialAsset()}) {
                if (!asset || asset == current || !listed.insert(asset.get()).second) continue;
                ImGui::PushID(asset.get());
                const bool use = ImGui::SmallButton(uiText("Use"));
                ImGui::PopID();
                ImGui::SameLine();
                ImGui::TextWrapped(uiText("%s  (%s, slot %llu)"), materialName(asset), nodeCaption(*node),
                    static_cast<unsigned long long>(slot->slotId()));
                if (use) return asset;
            }
        }
    }
    if (listed.empty()) ImGui::TextDisabled(uiText("No other scene materials"));
    return {};
}

const char* formatName(VertexFormat format) {
    switch (format) {
    case VertexFormat::Float32: return "Float32";
    case VertexFormat::UInt16: return "UInt16";
    case VertexFormat::UNorm8: return "UNorm8";
    }
    return uiText("Unknown");
}

void drawLayout(const VertexLayout& layout) {
    if (!ImGui::TreeNode(uiText("Vertex layout"))) return;
    const char* names[]{uiText("Position"), uiText("Normal"), "UV0", uiText("Tangent"), uiText("Bitangent"), "UV1", uiText("Joints"), uiText("Weights")};
    ImGui::Text(uiText("Stride  %zu bytes"), layout.strideBytes);
    for (const auto& field : layout.attributes) {
        const auto* name = field.location < std::size(names) ? names[field.location] : uiText("Custom");
        ImGui::Text("%u  %s  %s x%u  +%zu", field.location, name, formatName(field.format),
            field.components, field.offsetBytes);
    }
    ImGui::TreePop();
}

void drawVector(const char* name, const glm::vec3& v) {
    ImGui::Text("%s  %.4g  %.4g  %.4g", name, v.x, v.y, v.z);
}

void drawFace(const MeshAsset& asset, std::uint32_t face) {
    if (!ImGui::TreeNode(uiText("Face vertices"))) return;
    for (unsigned j = 0; j < 3; ++j) {
        const auto index = asset.indices[3 * face + j];
        const auto& vertex = asset.vertices[index];
        ImGui::Text(uiText("Vertex %u"), index);
        drawVector(uiText("Position"), vertex.position);
        if (asset.hasNormals) drawVector(uiText("Normal"), vertex.normal);
        if (asset.hasTangents) {
            drawVector(uiText("Tangent"), vertex.tangent);
            drawVector(uiText("Bitangent"), vertex.bitangent);
            if (asset.hasNormals) {
                const auto b = glm::cross(glm::dvec3(vertex.normal), glm::dvec3(vertex.tangent));
                const auto sign = glm::dot(b, glm::dvec3(vertex.bitangent));
                const bool valid = std::isfinite(sign) && sign != 0;
                ImGui::Text(uiText("Handedness  %s"), valid ? (sign < 0 ? "-1" : "+1") : uiText("undefined"));
            }
        }
    }
    ImGui::TreePop();
}

void drawFaceSelection(const MeshAsset& asset, MeshRange range, std::optional<std::uint32_t>& face,
    std::string& status) {
    const auto first = range.firstIndex / 3;
    const auto end = first + range.indexCount / 3;
    ImGui::Text(uiText("Face IDs  %u to %u"), first, end - 1);
    std::uint32_t requested = face.value_or(first);
    const bool choose = ImGui::RadioButton(uiText("Select face"), face.has_value());
    sameLineIfFits(uiText("Whole segment"), true);
    if (ImGui::RadioButton(uiText("Whole segment"), !face)) {
        face.reset();
        status.clear();
    }
    // BVH 的面号不按索引排序。只在切换或输入时查找，默认选该段最小的有效面号。
    const bool entered = face && ImGui::InputScalar(uiText("Face ID"), ImGuiDataType_U32, &requested, nullptr, nullptr,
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
        } else status = uiText("Choose a non-degenerate face in this segment.");
    }
    if (face && *face >= first && *face < end) drawFace(asset, *face);
}

} // 匿名命名空间结束

std::optional<SelectionItem> MeshInspector::drawSlots(const Scene& scene, const SceneNode& root, bool canSelect) {
    if (root.getMeshes().empty() && root.getChildren().empty()) return {};
    if (!ImGui::CollapsingHeader(uiText("Material slots"), ImGuiTreeNodeFlags_DefaultOpen)) return {};
    if (slotScene_ != scene.getInstanceId() || slotRoot_ != root.getId()) {
        slotScene_ = scene.getInstanceId();
        slotRoot_ = root.getId();
        slotFilter_[0] = 0;
        slotPage_ = 0;
    }
    ImGui::SetNextItemWidth(-1.f);
    if (ImGui::InputTextWithHint("##SlotFilter", uiText("Filter by node, mesh or material"), slotFilter_, sizeof(slotFilter_)))
        slotPage_ = 0;

    // 只借用当前页的节点与网格。其余槽只计数，不展开材质参数，也不把行号当成编辑目标。
    struct Row { const SceneNode* node; const Mesh* mesh; };
    std::array<Row, 4> rows{};
    const auto start = slotPage_ * rows.size();
    std::size_t count = 0;
    const auto matches = [&](std::string_view name) { return name.find(slotFilter_) != std::string_view::npos; };
    const auto visit = [&](auto&& self, const SceneNode& node) -> void {
        const auto& slots = node.getMeshes();
        if (!*slotFilter_ || matches(nodeCaption(node))) {
            // 整个节点都匹配时直接合计槽数，只访问与当前页重叠的槽。
            const auto first = (std::max)(start, count);
            const auto end = (std::min)(start + rows.size(), count + slots.size());
            for (auto i = first; i < end; ++i) rows[i - start] = {&node, slots[i - count].get()};
            count += slots.size();
        } else {
            for (const auto& slot : slots) {
                if (!matches(meshCaption(*slot)) && !matches(slot->materialSlot) &&
                    !matches(materialName(slot->effectiveMaterialAsset()))) continue;
                if (count >= start && count - start < rows.size()) rows[count - start] = {&node, slot.get()};
                ++count;
            }
        }
        for (const auto& child : node.getChildren()) self(self, *child);
    };
    visit(visit, root);
    if (!count) {
        ImGui::TextDisabled("%s", uiText("No matching material slots"));
        slotPage_ = 0;
        return {};
    }
    if (start >= count) {
        slotPage_ = 0;
        return {};
    }
    if (count > rows.size()) {
        ImGui::Text(uiText("Slots %zu–%zu of %zu"), start + 1, (std::min)(start + rows.size(), count), count);
        ImGui::BeginDisabled(!slotPage_);
        if (ImGui::SmallButton(uiText("Previous page"))) --slotPage_;
        ImGui::EndDisabled();
        sameLineIfFits(uiText("Next page"));
        ImGui::BeginDisabled(start + rows.size() >= count);
        if (ImGui::SmallButton(uiText("Next page"))) ++slotPage_;
        ImGui::EndDisabled();
    }
    for (auto [node, mesh] : rows) {
        if (!mesh) break;
        ImGui::Separator();
        ImGui::PushID(mesh);
        ImGui::BeginDisabled(!canSelect);
        const bool select = ImGui::SmallButton(uiText("Edit slot"));
        ImGui::EndDisabled();
        ImGui::PopID();
        ImGui::SameLine();
        ImGui::TextWrapped(uiText("%s  [slot %llu]%s"), nodeCaption(*node),
            static_cast<unsigned long long>(mesh->slotId()),
            mesh->visible && scene.isVisibleInHierarchy(node) ? "" : uiText(" (hidden)"));
        ImGui::TextWrapped(uiText("Mesh  %s"), mesh->name.empty() ? uiText("Unnamed") : meshCaption(*mesh));
        if (!mesh->materialSlot.empty()) ImGui::TextWrapped(uiText("Material slot  %s"), mesh->materialSlot.c_str());
        ImGui::TextWrapped(uiText("Base material  %s%s"), materialName(mesh->effectiveMaterialAsset()),
            mesh->hasMaterialOverrides() ? uiText(" (instance overrides)") : "");
        if (mesh->hasMaterialBindingOverride())
            ImGui::TextWrapped(uiText("Original  %s"), materialName(mesh->originalMaterialAsset()));
        if (mesh->sourceModel) ImGui::TextWrapped(uiText("Source  %s"), mesh->sourceModel->sourcePath.c_str());
        if (select && canSelect) return SelectionItem{node->getId(), mesh->slotId()};
    }
    return {};
}

bool MeshInspector::draw(Scene& scene, Mesh& mesh, EditHistory& history, AssetManager& assets,
    std::optional<std::uint32_t>& face) {
    const auto slot = MeshTarget::capture(scene, mesh);
    return slot && draw(scene, *slot, history, assets, face);
}

bool MeshInspector::draw(Scene& scene, const MeshTarget& slot, EditHistory& history, AssetManager& assets,
    std::optional<std::uint32_t>& face) {
    auto* selected = slot.resolve(scene);
    if (!selected) return false;
    auto& mesh = *selected;
    if (!target_ || !target_->sameTarget(slot)) {
        target_ = slot;
        scope_.reset();
        status_.clear();
    }
    bool changed = false;
    const auto publish = [&](bool ok, const char* failure) {
        changed |= ok;
        status_ = ok ? "" : failure;
    };
    ImGui::PushID(&mesh);
    ImGui::TextWrapped(uiText("Mesh  %s"), mesh.name.empty() ? uiText("Unnamed") : meshCaption(mesh));
    ImGui::TextWrapped(uiText("Submesh  %s"), mesh.primitiveId.empty() ? uiText("Default") : mesh.primitiveId.c_str());
    bool visible = mesh.visible;
    if (ImGui::Checkbox(uiText("Mesh visible"), &visible))
        publish(setMeshVisible(history, scene, mesh, visible), uiText("Visibility unchanged."));
    sameLineIfFits(uiText("Isolate"));
    if (ImGui::SmallButton(uiText("Isolate")))
        publish(isolateMesh(history, scene, mesh), uiText("Isolation unchanged."));
    if (auto material = drawMaterialChoices(scene, mesh))
        publish(setMeshMaterial(history, scene, mesh, material), uiText("Material replacement failed."));

    ImGui::Separator();
    const auto& geometry = mesh.geometryAsset();
    const bool ready = mesh.resource && mesh.resource->isValid();
    if (ready || geometry) {
        const auto vertices = ready ? mesh.resource->vertexCount() : geometry->vertices.size();
        const auto indices = ready ? mesh.resource->indexCount() : geometry->indices.size();
        const auto type = ready ? mesh.resource->indexType() : geometry->indexType;
        ImGui::Text(uiText("%zu vertices  %zu indices  %s"), vertices, indices, type == IndexType::UInt16 ? "UInt16" : "UInt32");
        if (ready) drawLayout(mesh.resource->layout());
        const auto* part = geometry ? geometry->primitive(mesh.primitiveId) : nullptr;
        const auto levels = part ? part->levels.size() : 1;
        ImGui::Text(uiText("LOD %zu  (%zu levels)"), mesh.lod, levels);
        if (levels > 1) {
            ImGui::BeginDisabled(!ready || !mesh.lod);
            const bool previous = ImGui::SmallButton(uiText("Previous LOD"));
            ImGui::EndDisabled();
            sameLineIfFits(uiText("Next LOD"));
            ImGui::BeginDisabled(!ready || mesh.lod + 1 >= levels);
            const bool next = ImGui::SmallButton(uiText("Next LOD"));
            ImGui::EndDisabled();
            if (previous || next) {
                const bool applied = setMeshLod(history, scene, mesh, previous ? mesh.lod - 1 : mesh.lod + 1);
                if (applied) face.reset();
                publish(applied, uiText("Could not switch LOD."));
            }
        }
        const auto range = mesh.range.value_or(MeshRange{0, static_cast<std::uint32_t>(indices)});
        ImGui::Text(uiText("First index %u  Count %u  Faces %u"), range.firstIndex, range.indexCount, range.indexCount / 3);
        if (mesh.localBounds.isValid()) {
            drawVector(uiText("Local min"), mesh.localBounds.min);
            drawVector(uiText("Local max"), mesh.localBounds.max);
        } else ImGui::TextDisabled(uiText("No local bounds"));
        if (geometry) {
            ImGui::Text(uiText("Degenerate faces  %zu total"), geometry->degenerateFaces);
            if (part && mesh.lod < levels) ImGui::Text(uiText("In this LOD  %zu"), part->levels[mesh.lod].degenerateFaces);
            ImGui::Text(uiText("Normals  %s    Tangents  %s"), geometry->hasNormals ? uiText("Yes") : uiText("No"), geometry->hasTangents ? uiText("Yes") : uiText("No"));
        }
        if (geometry && geometry->bvh && mesh.matchesGeometryRange() && range.indexCount) {
            if (geometry->deformation) {
                face.reset();
                ImGui::TextWrapped(uiText("Deformed mesh selection uses the current posed bounds."));
            } else {
                drawFaceSelection(*geometry, range, face, status_);
            }
            ImGui::SeparatorText(uiText("Recalculate"));
            if (ImGui::RadioButton(uiText("Copy for this slot"), scope_ == MeshEditScope::Instance)) scope_ = MeshEditScope::Instance;
            if (ImGui::RadioButton(uiText("Shared geometry"), scope_ == MeshEditScope::Shared)) scope_ = MeshEditScope::Shared;
            ImGui::TextWrapped(uiText("Shared edits affect %zu objects in this scene, including hidden slots."), meshUserCount(scene, mesh));
            if (!scope_) ImGui::TextDisabled(uiText("Choose an edit scope first"));
            std::optional<MeshBasisMode> mode;
            ImGui::BeginDisabled(!ready || !scope_);
            if (ImGui::Button(uiText("Normals"))) mode = MeshBasisMode::Normals;
            sameLineIfFits(uiText("Tangents"));
            ImGui::BeginDisabled(!geometry->hasNormals || !geometry->hasTexCoords);
            if (ImGui::Button(uiText("Tangents"))) mode = MeshBasisMode::Tangents;
            ImGui::EndDisabled();
            sameLineIfFits(uiText("Both"));
            ImGui::BeginDisabled(!geometry->hasTexCoords);
            if (ImGui::Button(uiText("Both"))) mode = MeshBasisMode::NormalsAndTangents;
            ImGui::EndDisabled();
            ImGui::EndDisabled();
            if (!geometry->hasTexCoords) ImGui::TextDisabled(uiText("Tangents require UV0"));
            if (mode && scope_) publish(editMeshBasis(history, scene, assets, mesh, *scope_, *mode, face),
                uiText("Geometry unchanged. Check the selection, UVs and device."));
        } else ImGui::TextDisabled(uiText("No editable CPU triangles"));
    }
    if (!ready) ImGui::TextDisabled(uiText("GPU geometry unavailable"));
    if (!status_.empty()) ImGui::TextWrapped("%s", status_.c_str());
    ImGui::PopID();
    return changed;
}

} // 命名空间 realtimerenderingengine 结束
