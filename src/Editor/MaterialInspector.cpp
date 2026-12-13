#include "InspectorLayout.h"
#include "MaterialInspector.h"
#include <imgui.h>
#include <algorithm>
#include <array>
#include <Assets/MeshResource.h>

namespace realtimerenderingengine {
namespace {
const char* label(std::string_view id) {
    if (id == "baseColor") return "Base Color";
    if (id == "emissive") return "Emissive Color";
    if (id == "alphaMode") return "Alpha Mode";
    if (id == "alphaCutoff") return "Alpha Cutoff";
    if (id == "doubleSided") return "Double Sided";
    if (id == "ior") return "Index of Refraction";
    if (id == "thickness") return "Glass Thickness (world units)";
    if (id == "absorption") return "Absorption (per world unit)";
    if (id == "weightedTransparency") return "Weighted Transparency";
    if (id == "shadingModel") return "Shading Model";
    if (id == "toon.light") return "Light Color";
    if (id == "toon.shadow") return "Shadow Color";
    if (id == "toon.highlight") return "Highlight Color";
    if (id == "toon.rim") return "Rim Color";
    if (id == "toon.threshold") return "Light Threshold";
    if (id == "toon.feather") return "Band Feather";
    if (id == "toon.highlightThreshold") return "Highlight Threshold";
    if (id == "toon.rimThreshold") return "Rim Threshold";
    if (id == "toon.halfLambert") return "Half-Lambert";
    if (id == "toon.outlineWidth") return "Outline Width (display px)";
    if (id == "toon.outlineColor") return "Outline Color";
    if (id == "map.toonRamp") return "Light Ramp";
    if (id == "map.toonFace") return "Face Mask";
    if (id == "uv.toonFace") return "Face Mask UV";
    if (id == "normalScale") return "Normal Scale";
    if (id == "occlusionStrength") return "Occlusion Strength";
    if (id == "roughness") return "Roughness";
    if (id == "metallic") return "Metallic";
    if (id == "opacity") return "Opacity";
    if (id == "transmission") return "Transmission";
    return id.data();
}

template<class T, std::size_t N>
bool choose(const char* name, T& selected, const char* const (&items)[N]) {
    int index = static_cast<int>(selected);
    if (!ImGui::Combo(name, &index, items, static_cast<int>(N))) return false;
    selected = static_cast<T>(index);
    return true;
}

bool activeField(const MaterialParameter& parameter, const Material& material) {
    if (!parameter.appliesTo(material)) return false;
    if (parameter.id == "alphaCutoff") return material.alphaMode == MaterialAlphaMode::Mask;
    if (parameter.id == "transmission")
        return material.alphaMode == MaterialAlphaMode::Auto || material.alphaMode == MaterialAlphaMode::Blend;
    if (parameter.id == "ior" || parameter.id == "thickness" || parameter.id == "absorption")
        return material.hasTransmission();
    if (parameter.id == "weightedTransparency") return material.isTransparent() && !material.hasTransmission();
    if (parameter.id == "toon.outlineWidth" || parameter.id == "toon.outlineColor") return !material.isTransparent();
    return true;
}

void drawTextureActions(MaterialTextures& textures, Scene& scene, const MaterialTarget& target,
    const MaterialParameter& parameter, const MaterialTexture& image) {
    ImGui::BeginDisabled(textures.busy());
    if (ImGui::SmallButton("Choose image")) textures.choose(scene, target, parameter.id);
    if (parameter.semantic == TextureSemantic::MetallicRoughness) {
        sameLineIfFits("Choose ORM");
        if (ImGui::SmallButton("Choose ORM")) textures.choose(scene, target, parameter.id, true);
        ImGui::TextDisabled("ORM replaces occlusion (R) and roughness / metallic (G / B)");
    }
    if (image && ImGui::TreeNode("Sampler")) {
        auto sampler = image->desc().sampler;
        auto v = sampler.wrapV();
        bool changed = choose("U", sampler.addressMode, {"Repeat", "Mirror", "Clamp"});
        changed |= choose("V", v, {"Repeat", "Mirror", "Clamp"});
        sampler.addressModeV = v;
        changed |= choose("Minify", sampler.minFilter, {"Nearest", "Linear"});
        changed |= choose("Magnify", sampler.magFilter, {"Nearest", "Linear"});
        changed |= choose("Mip filter", sampler.mipmapMode, {"None", "Nearest", "Linear"});
        if (changed) textures.resample(scene, target, parameter.id, sampler);
        ImGui::TreePop();
    }
    ImGui::EndDisabled();
}

bool editLinearColor(const char* name, glm::vec3& linear) {
    ImGui::Text("%s (linear RGB)", name);
    ImGui::BeginGroup();
    const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
    ImGui::SetNextItemWidth(-ImGui::GetFrameHeight() - gap);
    bool changed = ImGui::ColorEdit3(name, &linear.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR |
        ImGuiColorEditFlags_DisplayRGB | ImGuiColorEditFlags_InputRGB | ImGuiColorEditFlags_NoLabel |
        ImGuiColorEditFlags_NoSmallPreview | ImGuiColorEditFlags_NoOptions | ImGuiColorEditFlags_NoDragDrop);
    ImGui::SameLine(0.f, gap);
    const auto preview = materialPreviewColor(linear);
    auto encoded = preview;
    // 选色器输入和预览均为 sRGB。只回写实际编辑的通道，避免把其他 HDR 值压到 1。
    if (ImGui::ColorEdit3("sRGB", &encoded.x, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel |
        ImGuiColorEditFlags_InputRGB | ImGuiColorEditFlags_Float)) {
        const auto decoded = glm::convertSRGBToLinear(encoded);
        for (int i = 0; i < 3; ++i) {
            if (preview[i] != encoded[i]) linear[i] = decoded[i];
        }
        changed = true;
    }
    ImGui::EndGroup();
    return changed;
}

bool drawValue(const MaterialParameter& parameter, MaterialValue& value) {
    const auto* name = label(parameter.id);
    const bool color = parameter.domain == MaterialDomain::LinearRGB && std::holds_alternative<glm::vec3>(value);
    const bool separate = !color && !std::holds_alternative<bool>(value) &&
        !std::holds_alternative<MaterialUV>(value) && !std::holds_alternative<MaterialTexture>(value);
    const auto caption = separate ? fieldLabel(name) : std::string(name);
    name = caption.c_str();
    if (auto* scalar = std::get_if<float>(&value)) {
        if (parameter.maximum <= 3.f)
            return ImGui::SliderFloat(name, scalar, parameter.minimum, parameter.maximum, "%.3f", ImGuiSliderFlags_AlwaysClamp);
        return ImGui::DragFloat(name, scalar, .01f, parameter.minimum, parameter.maximum, "%.3f", ImGuiSliderFlags_AlwaysClamp);
    }
    if (auto* rgb = std::get_if<glm::vec3>(&value)) {
        if (color) return editLinearColor(name, *rgb);
        return ImGui::DragFloat3(name, &rgb->x, .01f, parameter.minimum, parameter.maximum, "%.3f", ImGuiSliderFlags_AlwaysClamp);
    }
    if (auto* flag = std::get_if<bool>(&value)) return ImGui::Checkbox(name, flag);
    if (auto* mode = std::get_if<MaterialAlphaMode>(&value))
        return choose(name, *mode, {"Auto", "Opaque", "Mask", "Blend"});
    if (auto* workflow = std::get_if<MaterialWorkflow>(&value))
        return choose(name, *workflow, {"Default", "Metallic Roughness", "Specular Glossiness"});
    if (auto* model = std::get_if<ShadingModel>(&value))
        return choose(name, *model, {"Lit", "Toon"});
    if (auto* uv = std::get_if<MaterialUV>(&value)) {
        ImGui::BeginGroup();
        ImGui::TextUnformatted(name);
        int set = static_cast<int>(uv->set);
        bool changed = ImGui::Combo("UV set", &set, "UV0\0UV1\0");
        uv->set = static_cast<unsigned>(set);
        changed |= ImGui::DragFloat2("Scale", &uv->scale.x, .01f);
        changed |= ImGui::DragFloat2("Offset", &uv->offset.x, .01f);
        changed |= ImGui::DragFloat(fieldLabel("Rotation (radians)").c_str(), &uv->rotation, .01f);
        ImGui::EndGroup();
        return changed;
    }
    const auto& texture = std::get<MaterialTexture>(value);
    ImGui::Text("%s  %s", name, parameter.domain == MaterialDomain::SRGB ? "sRGB" : "Linear");
    if (texture) ImGui::TextWrapped("%s  %u x %u", texture->desc().debugName.c_str(), texture->width(), texture->height());
    else ImGui::TextDisabled("No texture");
    return false;
}
}

bool MaterialInspector::drawHistory(Scene& scene, EditHistory& history) {
    ImGui::BeginDisabled(!history.canUndo());
    const bool undo = ImGui::Button("Undo");
    ImGui::EndDisabled();
    if (!history.canUndo() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("No edit to undo");
    ImGui::SameLine();
    ImGui::BeginDisabled(!history.canRedo());
    const bool redo = ImGui::Button("Redo");
    ImGui::EndDisabled();
    if (!history.canRedo() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("No edit to redo");
    bool changed = false;
    if (undo || redo) {
        activeId_.clear();
        changed = undo ? history.undo(scene) : history.redo(scene);
        status_ = changed ? "" : "Target or value changed. History was not applied.";
    }
    return changed;
}

bool MaterialInspector::draw(Scene& scene, Mesh& mesh, EditHistory& history, bool scenePresented,
    MaterialTextures* textures) {
    const auto asset = mesh.effectiveMaterialAsset();
    if (!asset) {
        ImGui::TextDisabled("No material asset");
        return false;
    }
    if (ImGui::RadioButton(narrowInspector() ? "Instance" : "Only this instance", scope_ == MaterialScope::Instance))
        scope_ = MaterialScope::Instance;
    sameLineIfFits("Shared asset", true);
    if (ImGui::RadioButton("Shared asset", scope_ == MaterialScope::Shared)) scope_ = MaterialScope::Shared;
    const auto target = MaterialTarget::capture(scene, mesh, scope_);
    if (!target) return false;
    const bool local = scope_ == MaterialScope::Instance;
    const auto nodes = target->affectedNodes(scene);
    if (ImGui::TreeNode("references", "Source and references (%zu)", nodes.size())) {
        ImGui::TextWrapped("Source  %s", asset->name.c_str());
        ImGui::TextWrapped("%s", target->assetKey().empty() ? "Session material" : target->assetKey().c_str());
        for (auto id : nodes) {
            auto* node = scene.findNode(id);
            ImGui::Text("%s [%llu]%s", node->GetName().c_str(), static_cast<unsigned long long>(id),
                scene.isVisibleInHierarchy(node) ? "" : " (hidden)");
        }
        ImGui::TreePop();
    }
    if (!scenePresented) ImGui::TextDisabled("Scene preview unavailable");
    if (local && !nodes.empty() && !scene.isVisibleInHierarchy(scene.findNode(nodes.front())))
        ImGui::TextDisabled("Selected object is hidden");
    if (!local) ImGui::TextWrapped("Shared edits affect inheriting fields, including references in other scenes.");
    const Material material = local ? mesh.resolvedMaterial() : asset->material;
    bool changed = false;
    if (local && mesh.hasMaterialOverrides() && ImGui::Button("Reset Material to Asset")) {
        changed = resetMaterialOverrides(history, scene, *target);
        status_ = changed ? "" : "Reset rejected";
        return changed;
    }

    ImGui::PushID(&mesh);
    ImGui::PushID(static_cast<int>(scope_));
    // 常用参数始终可见。其余字段保留 schema 顺序和原有覆盖语义。
    constexpr std::array common{"baseColor", "roughness", "metallic", "shadingModel"};
    const auto drawParameter = [&](const MaterialParameter& parameter) {
        const bool overridden = mesh.materialInstance && mesh.materialInstance->overrides.find(parameter.id);
        const bool applicable = activeField(parameter, material);
        // 切换工作流后仍可单独移除不再生效的覆盖。
        if (!applicable && !(local && overridden)) return;
        ImGui::PushID(parameter.id.data());
        auto value = parameter.read(material);
        const auto* uv = std::get_if<MaterialUV>(&value);
        ImGui::Separator();
        ImGui::TextDisabled("%s", local ? (overridden ? "Override" : "Inherited") :
            (overridden ? "Shared (selected instance overrides this)" : "Shared"));
        if (uv && (!mesh.resource || !mesh.resource->hasUV(uv->set)))
            ImGui::TextColored(ImVec4(1, .6f, .25f, 1), "Mesh has no UV%u", uv->set);
        const auto submit = [&](std::optional<MaterialValue> next, bool continuation = false) {
            const bool applied = editMaterial(history, scene, *target, {{std::string(parameter.id), next}}, continuation);
            if (applied) status_.clear();
            else if (uv) status_ = "UV edit rejected. Check UV availability on inheriting meshes and the transform.";
            else status_ = "No change. Check value range and target.";
            changed |= applied;
            return applied;
        };
        if (local) {
            ImGui::SameLine();
            if (ImGui::SmallButton(overridden ? "Reset" : "Override")) {
                if (overridden) submit(std::nullopt);
                else submit(value);
            }
        }
        if (!applicable) {
            ImGui::TextDisabled("%s (inactive)", parameter.id.data());
        } else if (parameter.semantic != TextureSemantic::None) {
            drawValue(parameter, value);
            const auto& image = std::get<MaterialTexture>(value);
            if (parameter.semantic == TextureSemantic::Normal && !mesh.hasTangents)
                ImGui::TextDisabled("Normal mapping requires tangents on this mesh");
            if (textures) drawTextureActions(*textures, scene, *target, parameter, image);
            if (image && ImGui::SmallButton("Clear")) submit(MaterialTexture{});
        } else {
            const bool edited = drawValue(parameter, value);
            const int frame = ImGui::GetFrameCount();
            const bool continuing = activeId_ == parameter.id && lastActiveFrame_ == frame - 1 && !ImGui::IsItemActivated();
            // 被拒绝的首个拖动值没有建立命令，不能把后面的合法输入合并到上次点击。
            const bool applied = edited && submit(value, continuing);
            if (ImGui::IsItemActive()) {
                if (applied || continuing) activeId_ = parameter.id;
                else activeId_.clear();
                lastActiveFrame_ = frame;
            }
        }
        ImGui::PopID();
    };
    for (const auto* id : common)
        drawParameter(*materialParameter(id));
    if (!narrowInspector() || ImGui::CollapsingHeader("More properties"))
        for (const auto& parameter : materialSchema())
            if (std::find(common.begin(), common.end(), parameter.id) == common.end()) drawParameter(parameter);
    ImGui::PopID();
    ImGui::PopID();
    return changed;
}

} // 命名空间 realtimerenderingengine 结束
