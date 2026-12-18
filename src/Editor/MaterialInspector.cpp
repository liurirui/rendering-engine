#include "WorkbenchText.h"
#include "InspectorLayout.h"
#include "MaterialInspector.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <utility>
#include <Assets/MeshResource.h>

namespace realtimerenderingengine {
namespace {
// ImGui 的颜色选择器也是弹窗。仅识别当前顶层弹窗的身份，另一个弹窗打开仍要取消。
ImGuiID topPopup() {
    const auto& stack = ImGui::GetCurrentContext()->OpenPopupStack;
    return stack.empty() ? 0 : stack.back().PopupId;
}

const char* label(std::string_view id) {
    if (id == "baseColor") return uiText("Base Color");
    if (id == "emissive") return uiText("Emissive Color");
    if (id == "emissiveStrength") return uiText("Emission multiplier");
    if (id == "alphaMode") return uiText("Alpha Mode");
    if (id == "alphaCutoff") return uiText("Alpha Cutoff");
    if (id == "doubleSided") return uiText("Double Sided");
    if (id == "ior") return uiText("Index of Refraction");
    if (id == "thickness") return uiText("Glass Thickness (world units)");
    if (id == "absorption") return uiText("Absorption (per world unit)");
    if (id == "terrainDetail") return uiText("Stylized Terrain");
    if (id == "foliageLighting") return uiText("Stylized Foliage");
    if (id == "weightedTransparency") return uiText("Weighted Transparency");
    if (id == "shadingModel") return uiText("Shading Model");
    if (id == "toon.light") return uiText("Light Color");
    if (id == "toon.shadow") return uiText("Shadow Color");
    if (id == "toon.highlight") return uiText("Highlight Color");
    if (id == "toon.rim") return uiText("Rim Color");
    if (id == "toon.threshold") return uiText("Light Threshold");
    if (id == "toon.feather") return uiText("Band Feather");
    if (id == "toon.highlightThreshold") return uiText("Highlight Threshold");
    if (id == "toon.rimThreshold") return uiText("Rim Threshold");
    if (id == "toon.halfLambert") return uiText("Half-Lambert");
    if (id == "toon.outlineWidth") return uiText("Outline Width (display px)");
    if (id == "toon.outlineColor") return uiText("Outline Color");
    if (id == "map.toonRamp") return uiText("Light Ramp");
    if (id == "map.toonFace") return uiText("Face Mask");
    if (id == "uv.toonFace") return uiText("Face Mask UV");
    if (id == "normalScale") return uiText("Normal Scale");
    if (id == "occlusionStrength") return uiText("Occlusion Strength");
    if (id == "clearcoat") return uiText("Clearcoat");
    if (id == "clearcoatRoughness") return uiText("Clearcoat roughness");
    if (id == "roughness") return uiText("Roughness");
    if (id == "metallic") return uiText("Metallic");
    if (id == "opacity") return uiText("Opacity");
    if (id == "transmission") return uiText("Transmission");
    return uiText(id.data());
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
    if (parameter.id == "normalScale") return material.hasNormalMap();
    if (parameter.id == "occlusionStrength") return material.hasAoMap();
    if (parameter.id == "clearcoatRoughness") return material.clearcoat > 0.f;
    if (parameter.id == "opacity") return material.alphaMode != MaterialAlphaMode::Opaque;
    if (parameter.id.substr(0, 3) == "uv.") {
        const auto* map = materialParameter("map." + std::string(parameter.id.substr(3)));
        return map && std::get<MaterialTexture>(map->read(material)) != nullptr;
    }
    if (parameter.id == "alphaCutoff") return material.alphaMode == MaterialAlphaMode::Mask;
    if (parameter.id == "transmission")
        return material.alphaMode == MaterialAlphaMode::Auto || material.alphaMode == MaterialAlphaMode::Blend;
    if (parameter.id == "ior" || parameter.id == "thickness" || parameter.id == "absorption")
        return material.hasTransmission();
    if (parameter.id == "weightedTransparency") return material.isTransparent() && !material.hasTransmission();
    if (parameter.id == "toon.outlineWidth" || parameter.id == "toon.outlineColor") return !material.isTransparent();
    return true;
}

// 分组只决定展示次序。字段类型、范围、工作流与覆盖仍由同一份材质参数表决定。
struct ParameterGroup {
    const char* title;
    std::vector<const MaterialParameter*> fields;

    ParameterGroup(const char* name, std::initializer_list<const char*> ids) : title(name) {
        for (auto id : ids) fields.push_back(materialParameter(id));
    }
};

void drawTextureActions(MaterialTextures& textures, Scene& scene, const MaterialTarget& target,
    const MaterialParameter& parameter, const MaterialTexture& image) {
    ImGui::BeginDisabled(textures.busy());
    if (ImGui::SmallButton(uiText("Choose image"))) textures.choose(scene, target, parameter.id);
    if (parameter.semantic == TextureSemantic::MetallicRoughness) {
        sameLineIfFits(uiText("Choose ORM"));
        if (ImGui::SmallButton(uiText("Choose ORM"))) textures.choose(scene, target, parameter.id, true);
        ImGui::TextDisabled(uiText("ORM replaces occlusion (R) and roughness / metallic (G / B)"));
    }
    if (image && ImGui::TreeNode(uiText("Sampler"))) {
        auto sampler = image->desc().sampler;
        auto v = sampler.wrapV();
        bool changed = choose("U", sampler.addressMode, {uiText("Repeat"), uiText("Mirror"), uiText("Clamp")});
        changed |= choose("V", v, {uiText("Repeat"), uiText("Mirror"), uiText("Clamp")});
        sampler.addressModeV = v;
        changed |= choose(uiText("Minify"), sampler.minFilter, {uiText("Nearest"), uiText("Linear")});
        changed |= choose(uiText("Magnify"), sampler.magFilter, {uiText("Nearest"), uiText("Linear")});
        changed |= choose(uiText("Mip filter"), sampler.mipmapMode, {uiText("None"), uiText("Nearest"), uiText("Linear")});
        if (changed) textures.resample(scene, target, parameter.id, sampler);
        ImGui::TreePop();
    }
    ImGui::EndDisabled();
}

bool editLinearColor(const char* name, glm::vec3& linear) {
    ImGui::Text(uiText("%s (linear RGB)"), name);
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
        return choose(name, *mode, {uiText("Auto"), uiText("Opaque"), uiText("Mask"), uiText("Blend")});
    if (auto* workflow = std::get_if<MaterialWorkflow>(&value))
        return choose(name, *workflow, {uiText("Default"), uiText("Metallic Roughness"), uiText("Specular Glossiness")});
    if (auto* model = std::get_if<ShadingModel>(&value))
        return choose(name, *model, {uiText("Lit"), uiText("Toon")});
    if (auto* uv = std::get_if<MaterialUV>(&value)) {
        ImGui::BeginGroup();
        ImGui::TextUnformatted(name);
        int set = static_cast<int>(uv->set);
        bool changed = ImGui::Combo(uiText("UV set"), &set, "UV0\0UV1\0");
        uv->set = static_cast<unsigned>(set);
        changed |= ImGui::DragFloat2(uiText("Scale"), &uv->scale.x, .01f);
        changed |= ImGui::DragFloat2(uiText("Offset"), &uv->offset.x, .01f);
        changed |= ImGui::DragFloat(fieldLabel(uiText("Rotation (radians)")).c_str(), &uv->rotation, .01f);
        ImGui::EndGroup();
        return changed;
    }
    const auto& texture = std::get<MaterialTexture>(value);
    ImGui::Text("%s  %s", name, parameter.domain == MaterialDomain::SRGB ? "sRGB" : uiText("Linear"));
    if (texture) ImGui::TextWrapped("%s  %u x %u", texture->desc().debugName.c_str(), texture->width(), texture->height());
    else ImGui::TextDisabled(uiText("No texture"));
    return false;
}
}

bool MaterialInspector::drawHistory(Scene& scene, EditHistory& history) {
    ImGui::BeginDisabled(!history.canUndo());
    const bool undo = ImGui::Button(uiText("Undo"));
    ImGui::EndDisabled();
    if (!history.canUndo() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip(uiText("No edit to undo"));
    ImGui::SameLine();
    ImGui::BeginDisabled(!history.canRedo());
    const bool redo = ImGui::Button(uiText("Redo"));
    ImGui::EndDisabled();
    if (!history.canRedo() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip(uiText("No edit to redo"));
    return (undo || redo) && applyHistory(scene, history, undo);
}

bool MaterialInspector::applyHistory(Scene& scene, EditHistory& history, bool undo) {
    if (undo ? !history.canUndo() : !history.canRedo()) return false;
    activeId_.clear();
    const bool changed = undo ? history.undo(scene) : history.redo(scene);
    status_ = changed ? "" : uiText("Target or value changed. History was not applied.");
    return changed;
}

void MaterialInspector::settlePreview(MaterialPreview& preview, const WorkbenchInput& input, bool validView) {
    pressed_ = input.leftDown;
    if (!pressed_) suppress_ = false;
    const bool cancel = !validView || !input.focused || input.key == WorkbenchKey::Escape ||
        (preview.active() && picker_ != topPopup());
    if (cancel && pressed_) suppress_ = true;
    if (!preview.active() || (!cancel && pressed_)) return;
    if (!preview.finish(!cancel)) {
        status_ = uiText("Material preview expired");
        suppress_ = pressed_;
    }
    picker_ = 0;
}

bool MaterialInspector::previewValue(MaterialPreview& preview, const std::vector<MaterialTarget>& targets,
    std::string_view id, const MaterialValue& value) {
    if (suppress_) return false;
    const bool ongoing = preview.active();
    if (!ongoing) picker_ = topPopup();
    if (!preview.update(targets, id, value) || (!pressed_ && !preview.finish(true))) {
        if (ongoing) suppress_ = pressed_;
        status_ = uiText("Material preview expired");
        return false;
    }
    status_.clear();
    return true;
}

bool MaterialInspector::drawBatch(Scene& scene, const WorkbenchSelection& selection, MaterialPreview& preview) {
    const auto selectedSlot = [](const SceneNode* node, SelectionItem item) -> Mesh* {
        if (!node) return nullptr;
        if (item.slot) return node->findMesh(*item.slot);
        const auto& slots = node->getMeshes();
        return slots.size() == 1 ? slots.front().get() : nullptr;
    };
    glm::vec3 color{};
    bool mixed = false;
    bool first = true;
    for (auto item : selection.items()) {
        const auto* node = scene.findNode(item.node);
        const auto* mesh = selectedSlot(node, item);
        if (!mesh || !mesh->visible || !scene.isVisibleInHierarchy(node) || !mesh->effectiveMaterialAsset()) {
            ImGui::TextWrapped("%s", uiText("Batch color unavailable"));
            return false;
        }
        const auto next = mesh->resolvedMaterial().diffuseColor;
        if (!first && next != color) mixed = true;
        first = false;
        color = next;
    }
    ImGui::SeparatorText(uiText("Instance"));
    ImGui::TextWrapped("%s", uiText(mixed ? "Mixed colors" : "Batch color"));
    ImGui::PushID("BatchColor");
    const bool changed = editLinearColor(uiText("Base Color"), color);
    ImGui::PopID();
    if (!changed) return false;

    // 只有改色时才复制槽键和材质身份。保留选择顺序，末项是拖回原值时的主选基准。
    std::vector<MaterialTarget> targets;
    targets.reserve(selection.items().size());
    for (auto item : selection.items()) {
        const auto* node = scene.findNode(item.node);
        const auto* mesh = selectedSlot(node, item);
        if (!mesh) return false;
        auto target = MaterialTarget::capture(scene, MeshTarget::capture(scene, *node, *mesh), MaterialScope::Instance);
        if (!target) return false;
        targets.push_back(std::move(*target));
    }
    return previewValue(preview, targets, "baseColor", color);
}

bool MaterialInspector::draw(Scene& scene, Mesh& mesh, EditHistory& history, bool scenePresented,
    MaterialTextures* textures, MaterialPreview* preview) {
    const auto slot = MeshTarget::capture(scene, mesh);
    return slot && draw(scene, *slot, history, scenePresented, textures, preview);
}

bool MaterialInspector::draw(Scene& scene, const MeshTarget& slot, EditHistory& history, bool scenePresented,
    MaterialTextures* textures, MaterialPreview* preview) {
    auto* selected = slot.resolve(scene);
    if (!selected) return false;
    auto& mesh = *selected;
    const auto asset = mesh.effectiveMaterialAsset();
    if (!asset) {
        ImGui::TextDisabled(uiText("No material asset"));
        return false;
    }
    if (ImGui::RadioButton(narrowInspector() ? uiText("Instance") : uiText("Only this instance"), scope_ == MaterialScope::Instance))
        scope_ = MaterialScope::Instance;
    sameLineIfFits(uiText("Shared asset"), true);
    if (ImGui::RadioButton(uiText("Shared asset"), scope_ == MaterialScope::Shared)) scope_ = MaterialScope::Shared;
    const auto target = MaterialTarget::capture(scene, slot, scope_);
    if (!target) return false;
    const bool local = scope_ == MaterialScope::Instance;
    const auto nodes = target->affectedNodes(scene);
    if (ImGui::TreeNode("references", uiText("Source and references (%zu)"), nodes.size())) {
        ImGui::TextWrapped(uiText("Source  %s"), asset->name.c_str());
        ImGui::TextWrapped("%s", target->assetKey().empty() ? uiText("Session material") : target->assetKey().c_str());
        for (auto id : nodes) {
            auto* node = scene.findNode(id);
            ImGui::Text("%s [%llu]%s", nodeCaption(*node), static_cast<unsigned long long>(id),
                scene.isVisibleInHierarchy(node) ? "" : uiText(" (hidden)"));
        }
        ImGui::TreePop();
    }
    if (!scenePresented) ImGui::TextDisabled(uiText("Scene preview unavailable"));
    if (local && !nodes.empty() && !scene.isVisibleInHierarchy(scene.findNode(nodes.front())))
        ImGui::TextDisabled(uiText("Selected object is hidden"));
    if (!local) ImGui::TextWrapped(uiText("Shared edits affect inheriting fields, including references in other scenes."));
    const Material material = local ? mesh.resolvedMaterial() : asset->material;
    bool changed = false;
    if (local && mesh.hasMaterialOverrides() && ImGui::Button(uiText("Reset Material to Asset"))) {
        changed = resetMaterialOverrides(history, scene, *target);
        status_ = changed ? "" : uiText("Reset rejected");
        return changed;
    }

    ImGui::PushID(&mesh);
    ImGui::PushID(static_cast<int>(scope_));
    const auto drawParameter = [&](const MaterialParameter& parameter, bool applicable, bool overridden) {
        ImGui::PushID(parameter.id.data());
        auto value = parameter.read(material);
        const auto* uv = std::get_if<MaterialUV>(&value);
        ImGui::Separator();
        ImGui::TextDisabled("%s", local ? (overridden ? uiText("Override") : uiText("Inherited")) :
            (overridden ? uiText("Shared (selected instance overrides this)") : uiText("Shared")));
        if (uv && (!mesh.resource || !mesh.resource->hasUV(uv->set)))
            ImGui::TextColored(ImVec4(1, .6f, .25f, 1), uiText("Mesh has no UV%u"), uv->set);
        const auto submit = [&](std::optional<MaterialValue> next, bool continuation = false) {
            const bool applied = editMaterial(history, scene, *target, {{std::string(parameter.id), next}}, continuation);
            if (applied) status_.clear();
            else if (uv) status_ = uiText("UV edit rejected. Check UV availability on inheriting meshes and the transform.");
            else status_ = uiText("No change. Check value range and target.");
            changed |= applied;
            return applied;
        };
        if (local) {
            ImGui::SameLine();
            if (ImGui::SmallButton(overridden ? uiText("Reset") : uiText("Override"))) {
                if (overridden) submit(std::nullopt);
                else submit(value);
            }
        }
        if (!applicable) {
            ImGui::TextDisabled(uiText("%s (inactive)"), label(parameter.id));
        } else if (parameter.semantic != TextureSemantic::None) {
            drawValue(parameter, value);
            const auto& image = std::get<MaterialTexture>(value);
            if (parameter.semantic == TextureSemantic::Normal && !mesh.hasTangents)
                ImGui::TextDisabled(uiText("Normal mapping requires tangents on this mesh"));
            if (textures) drawTextureActions(*textures, scene, *target, parameter, image);
            if (image && ImGui::SmallButton(uiText("Clear"))) submit(MaterialTexture{});
        } else {
            const bool edited = drawValue(parameter, value);
            const int frame = ImGui::GetFrameCount();
            const bool continuing = activeId_ == parameter.id && lastActiveFrame_ == frame - 1 && !ImGui::IsItemActivated();
            // 被拒绝的首个拖动值没有建立命令，不能把后面的合法输入合并到上次点击。
            const bool continuous = std::holds_alternative<float>(value) || std::holds_alternative<glm::vec3>(value) ||
                std::holds_alternative<MaterialUV>(value);
            const bool applied = edited && (preview && continuous ?
                previewValue(*preview, {*target}, parameter.id, value) : submit(value, continuing));
            if (preview && continuous) changed |= applied;
            if (ImGui::IsItemActive()) {
                if (applied || continuing) activeId_ = parameter.id;
                else activeId_.clear();
                lastActiveFrame_ = frame;
            }
        }
        ImGui::PopID();
    };
    static const ParameterGroup groups[] = {
        {nullptr, {"baseColor", "roughness", "metallic", "shadingModel"}},
        {"Emission", {"emissive", "emissiveStrength", "map.emissive"}},
        {"Surface", {"workflow", "map.baseColor", "ambient", "specular", "map.specular", "map.reflection",
            "map.metallicRoughness", "map.metallic", "map.roughness"}},
        {"Normals and occlusion", {"map.normal", "normalScale", "map.occlusion", "occlusionStrength"}},
        {"Coating", {"clearcoat", "clearcoatRoughness"}},
        {"Transparency and transmission", {"alphaMode", "alphaCutoff", "opacity", "doubleSided",
            "transmission", "ior", "thickness", "absorption", "weightedTransparency"}},
        {"Toon lighting", {"toon.light", "toon.shadow", "toon.highlight", "toon.rim", "toon.threshold",
            "toon.feather", "toon.highlightThreshold", "toon.rimThreshold", "toon.halfLambert",
            "toon.outlineWidth", "toon.outlineColor", "map.toonRamp", "map.toonFace"}},
        {"Outdoor style", {"terrainDetail", "foliageLighting"}},
        {"Texture coordinates", {"uv.baseColor", "uv.emissive", "uv.normal", "uv.occlusion", "uv.specular",
            "uv.reflection", "uv.metallicRoughness", "uv.metallic", "uv.roughness", "uv.toonFace"}},
    };
    for (const auto& group : groups) {
        bool header = group.title != nullptr;
        for (const auto* field : group.fields) {
            const bool overridden = mesh.materialInstance && mesh.materialInstance->overrides.find(field->id);
            const bool applicable = activeField(*field, material);
            // 空组隐藏。切换工作流或移除贴图后，仍允许清掉暂时失效的实例覆盖。
            if (!applicable && !(local && overridden)) continue;
            if (header) {
                if (field->id == "emissive" && (material.emissiveColor != glm::vec3(0.f) || material.hasEmissiveMap()))
                    ImGui::SetNextItemOpen(true, ImGuiCond_Once);
                if (!ImGui::TreeNodeEx(uiText(group.title), ImGuiTreeNodeFlags_SpanAvailWidth |
                        ImGuiTreeNodeFlags_NoTreePushOnOpen)) break;
                header = false;
            }
            drawParameter(*field, applicable, overridden);
        }
    }
    ImGui::PopID();
    ImGui::PopID();
    return changed;
}

} // 命名空间 realtimerenderingengine 结束
