#include "MaterialSchema.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>

NAMESPACE_START

bool sameMaterialValue(const MaterialValue& a, const MaterialValue& b) {
    if (a.index() != b.index()) return false;
    const auto equal = [](float x, float y) { return x == y || (std::isnan(x) && std::isnan(y)); };
    if (const auto* x = std::get_if<float>(&a)) return equal(*x, std::get<float>(b));
    if (const auto* x = std::get_if<glm::vec3>(&a)) {
        const auto& y = std::get<glm::vec3>(b);
        return equal(x->r, y.r) && equal(x->g, y.g) && equal(x->b, y.b);
    }
    if (const auto* x = std::get_if<MaterialUV>(&a)) {
        const auto& y = std::get<MaterialUV>(b);
        return x->set == y.set && equal(x->rotation, y.rotation) &&
            equal(x->offset.x, y.offset.x) && equal(x->offset.y, y.offset.y) &&
            equal(x->scale.x, y.scale.x) && equal(x->scale.y, y.scale.y);
    }
    return a == b;
}

const std::vector<MaterialParameter>& materialSchema() {
    using Domain = MaterialDomain;
    using Slot = TextureSemantic;
    using Technique = MaterialTechnique;
    constexpr float hdr = std::numeric_limits<float>::max();
    static const std::vector<MaterialParameter> schema{
        {"shadingModel", &Material::shadingModel},
        {"toon.light", &Material::toonLightColor, 0, hdr, Domain::LinearRGB, Slot::None, Technique::Toon},
        {"toon.shadow", &Material::toonShadowColor, 0, hdr, Domain::LinearRGB, Slot::None, Technique::Toon},
        {"toon.highlight", &Material::toonHighlightColor, 0, hdr, Domain::LinearRGB, Slot::None, Technique::Toon},
        {"toon.rim", &Material::toonRimColor, 0, hdr, Domain::LinearRGB, Slot::None, Technique::Toon},
        {"toon.threshold", &Material::toonThreshold, 0, 1, Domain::Data, Slot::None, Technique::Toon},
        {"toon.feather", &Material::toonFeather, 0, .5f, Domain::Data, Slot::None, Technique::Toon},
        {"toon.highlightThreshold", &Material::toonHighlightThreshold, 0, 1, Domain::Data, Slot::None, Technique::Toon},
        {"toon.rimThreshold", &Material::toonRimThreshold, 0, 1, Domain::Data, Slot::None, Technique::Toon},
        {"toon.halfLambert", &Material::toonHalfLambert, 0, 1, Domain::Data, Slot::None, Technique::Toon},
        {"toon.outlineWidth", &Material::toonOutlineWidth, 0, Material::maxToonOutlineWidth, Domain::Data, Slot::None, Technique::Toon},
        {"toon.outlineColor", &Material::toonOutlineColor, 0, hdr, Domain::LinearRGB, Slot::None, Technique::Toon},
        {"map.toonRamp", &Material::toonRamp, 0, 1, Domain::Data, Slot::ToonRamp, Technique::Toon},
        {"map.toonFace", &Material::toonFaceMask, 0, 1, Domain::Data, Slot::ToonFace, Technique::Toon},
        {"uv.toonFace", &Material::toonFaceUV, 0, 1, Domain::Data, Slot::None, Technique::Toon},
        {"workflow", &Material::workflow, 0, 1, Domain::Data, Slot::None, Technique::Lit},
        {"ambient", &Material::ambientColor, 0, hdr, Domain::LinearRGB},
        {"baseColor", &Material::diffuseColor, 0, hdr, Domain::LinearRGB},
        {"specular", &Material::specularColor, 0, hdr, Domain::LinearRGB, Slot::None, Technique::SpecularGlossiness},
        {"emissive", &Material::emissiveColor, 0, hdr, Domain::LinearRGB},
        {"metallic", &Material::metallic, 0, 1, Domain::Data, Slot::None, Technique::Lit},
        {"terrainDetail", &Material::terrainDetail, 0, 1, Domain::Data, Slot::None, Technique::Lit},
        {"foliageLighting", &Material::foliageLighting, 0, 1, Domain::Data, Slot::None, Technique::Lit},
        {"roughness", &Material::roughness, 0, 1, Domain::Data, Slot::None, Technique::Lit},
        {"shininess", &Material::shininess, 0, hdr, Domain::Data, Slot::None, Technique::CustomOnly},
        {"opacity", &Material::opacity},
        {"ior", &Material::refractiveIndex, 1, 3, Domain::Data, Slot::None, Technique::Lit},
        {"alphaMode", &Material::alphaMode},
        {"alphaCutoff", &Material::alphaCutoff},
        {"normalScale", &Material::normalScale, -hdr, hdr},
        {"occlusionStrength", &Material::occlusionStrength},
        {"doubleSided", &Material::doubleSided},
        {"transmission", &Material::transmission, 0, 1, Domain::Data, Slot::None, Technique::Lit},
        {"thickness", &Material::transmissionThickness, 0, hdr, Domain::Data, Slot::None, Technique::Lit},
        {"absorption", &Material::transmissionAbsorption, 0, hdr, Domain::Data, Slot::None, Technique::Lit},
        {"weightedTransparency", &Material::weightedTransparency},
        {"map.baseColor", &Material::diffuseMap, 0, 1, Domain::SRGB, Slot::BaseColor},
        {"map.normal", &Material::normalMap, 0, 1, Domain::Data, Slot::Normal},
        {"map.specular", &Material::specularMap, 0, 1, Domain::SRGB, Slot::Specular, Technique::SpecularGlossiness},
        {"map.reflection", &Material::reflectionMap, 0, 1, Domain::Data, Slot::Reflection, Technique::SpecularGlossiness},
        {"map.metallic", &Material::metallicMap, 0, 1, Domain::Data, Slot::Metallic, Technique::MetallicRoughness},
        {"map.roughness", &Material::roughnessMap, 0, 1, Domain::Data, Slot::Roughness, Technique::MetallicRoughness},
        {"map.metallicRoughness", &Material::metallicRoughnessMap, 0, 1, Domain::Data,
            Slot::MetallicRoughness, Technique::MetallicRoughness},
        {"map.occlusion", &Material::aoMap, 0, 1, Domain::Data, Slot::Occlusion},
        {"map.emissive", &Material::emissiveMap, 0, 1, Domain::SRGB, Slot::Emissive},
        {"uv.baseColor", &Material::baseColorUV, 0, 1, Domain::Data, Slot::None, Technique::Common},
        {"uv.normal", &Material::normalUV, 0, 1, Domain::Data, Slot::None, Technique::Common},
        {"uv.specular", &Material::specularUV, 0, 1, Domain::Data, Slot::None, Technique::SpecularGlossiness},
        {"uv.reflection", &Material::reflectionUV, 0, 1, Domain::Data, Slot::None, Technique::SpecularGlossiness},
        {"uv.metallic", &Material::metallicUV, 0, 1, Domain::Data, Slot::None, Technique::MetallicRoughness},
        {"uv.roughness", &Material::roughnessUV, 0, 1, Domain::Data, Slot::None, Technique::MetallicRoughness},
        {"uv.metallicRoughness", &Material::metallicRoughnessUV, 0, 1, Domain::Data, Slot::None, Technique::MetallicRoughness},
        {"uv.occlusion", &Material::occlusionUV, 0, 1, Domain::Data, Slot::None, Technique::Common},
        {"uv.emissive", &Material::emissiveUV, 0, 1, Domain::Data, Slot::None, Technique::Common},
        {"map.height", &Material::heightMap, 0, 1, Domain::Data, Slot::Height, Technique::CustomOnly}
    };
    return schema;
}

const MaterialParameter* materialParameter(std::string_view id) {
    for (const auto& parameter : materialSchema())
        if (parameter.id == id) return &parameter;
    return nullptr;
}

MaterialUV Material::* materialUVSlot(MaterialTexture Material::* slot) {
    for (const auto& parameter : materialSchema()) {
        const auto* field = std::get_if<MaterialTexture Material::*>(&parameter.member);
        if (!field || *field != slot) continue;
        const auto* uv = materialParameter("uv." + std::string(parameter.id.substr(4)));
        return uv ? std::get<MaterialUV Material::*>(uv->member) : nullptr;
    }
    return nullptr;
}

bool MaterialParameter::appliesTo(const Material& material) const {
    if (technique == MaterialTechnique::Common) return true;
    if (technique == MaterialTechnique::Toon) return material.shadingModel == ShadingModel::Toon;
    if (material.shadingModel != ShadingModel::Lit) return false;
    return technique == MaterialTechnique::Lit ||
        (technique == MaterialTechnique::MetallicRoughness && material.workflow == MaterialWorkflow::MetallicRoughness) ||
        (technique == MaterialTechnique::SpecularGlossiness && material.workflow == MaterialWorkflow::SpecularGlossiness);
}

MaterialValue MaterialParameter::read(const Material& material) const {
    return std::visit([&](auto field) -> MaterialValue { return material.*field; }, member);
}

bool MaterialParameter::accepts(const MaterialValue& value) const {
    if (value.index() != defaultValue().index()) return false;
    const auto inRange = [&](float v) { return std::isfinite(v) && v >= minimum && v <= maximum; };
    if (auto scalar = std::get_if<float>(&value)) return inRange(*scalar);
    if (auto v = std::get_if<glm::vec3>(&value)) return inRange(v->x) && inRange(v->y) && inRange(v->z);
    if (auto mode = std::get_if<MaterialAlphaMode>(&value))
        return *mode >= MaterialAlphaMode::Auto && *mode <= MaterialAlphaMode::Blend;
    if (auto workflow = std::get_if<MaterialWorkflow>(&value))
        return *workflow >= MaterialWorkflow::EngineDefault && *workflow <= MaterialWorkflow::SpecularGlossiness;
    if (auto model = std::get_if<ShadingModel>(&value))
        return *model == ShadingModel::Lit || *model == ShadingModel::Toon;
    if (auto uv = std::get_if<MaterialUV>(&value)) {
        return uv->set <= 1 && std::isfinite(uv->rotation) && std::isfinite(uv->scale.x) &&
            std::isfinite(uv->scale.y) && std::isfinite(uv->offset.x) && std::isfinite(uv->offset.y);
    }
    if (auto texture = std::get_if<MaterialTexture>(&value)) {
        if (!*texture) return true;
        const auto& desc = (*texture)->desc();
        return desc.kind == TextureKind::TwoD && desc.samples == 1 && hasUsage(desc.usage, TextureUsage::Sampled);
    }
    return true;
}

static void assignParameter(Material& material, const MaterialParameter& parameter, const MaterialValue& value) {
    std::visit([&](auto field) {
        using Value = std::decay_t<decltype(material.*field)>;
        material.*field = std::get<Value>(value);
    }, parameter.member);
}

bool MaterialParameter::write(Material& material, const MaterialValue& value) const {
    if (!accepts(value)) return false;
    assignParameter(material, *this, value);
    return true;
}

bool MaterialOverrides::set(std::string_view id, const MaterialValue& value) {
    const auto* parameter = materialParameter(id);
    if (!parameter || !parameter->accepts(value)) return false;
    values_.insert_or_assign(parameter->id, value);
    return true;
}

const MaterialValue* MaterialOverrides::find(std::string_view id) const {
    auto it = values_.find(id);
    return it == values_.end() ? nullptr : &it->second;
}

Material MaterialOverrides::resolve(const Material& base) const {
    Material result = base;
    applyTo(result);
    return result;
}

void MaterialOverrides::applyTo(Material& target) const {
    for (const auto& [id, value] : values_)
        assignParameter(target, *materialParameter(id), value);
}

void MaterialOverrides::capture(std::string_view id, const Material& source) {
    if (const auto* parameter = materialParameter(id))
        values_.insert_or_assign(parameter->id, parameter->read(source));
}

void MaterialOverrides::copyFrom(std::string_view id, const MaterialOverrides& source) {
    auto it = source.values_.find(id);
    if (it == source.values_.end()) reset(id);
    else values_.insert_or_assign(it->first, it->second);
}

MaterialOverrides MaterialOverrides::migrate(const Material& base, const Material& snapshot, LegacyMaterialMode mode) {
    MaterialOverrides result;
    for (const auto& parameter : materialSchema()) {
        // 旧版没有着色模型和逐槽 UV 参数。原有导入值即使超出新编辑范围也应无损迁移。
        if (parameter.id == "shadingModel" || parameter.id.substr(0, 3) == "uv.") continue;
        if (parameter.technique == MaterialTechnique::Toon && snapshot.shadingModel != ShadingModel::Toon) continue;
        auto value = parameter.read(snapshot);
        if (mode == LegacyMaterialMode::PreserveSnapshot || !sameMaterialValue(value, parameter.read(base)))
            result.values_.emplace(parameter.id, std::move(value));
    }
    return result;
}

NAMESPACE_END
