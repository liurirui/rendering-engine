#include <Assets/MaterialSchema.h>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace realtimerenderingengine;

namespace {
struct Sample : Texture2D {
    explicit Sample(TextureKind kind = TextureKind::TwoD, TextureUsage usage = TextureUsage::Sampled,
        unsigned samples = 1) : Texture2D(TextureDesc{}) {
        desc_.width = desc_.height = 1;
        desc_.usage = usage;
        desc_.kind = kind;
        desc_.samples = samples;
    }
};

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void verifySchema() {
    const auto& schema = materialSchema();
    require(schema.size() == 58, "missing material fields");
    for (const auto& parameter : schema) {
        require(!parameter.id.empty() && materialParameter(parameter.id) == &parameter, "invalid or repeated id");
        for (const auto& other : schema)
            require(&other == &parameter || parameter.member != other.member, "repeated member");
        Material material;
        require(parameter.write(material, parameter.defaultValue()), "invalid default");
        require((parameter.semantic != TextureSemantic::None) ==
            std::holds_alternative<MaterialTexture>(parameter.defaultValue()), "missing slot semantic");
    }
    Material material;
    const auto* strength = materialParameter("emissiveStrength");
    require(strength && material.emissiveStrength == 1.f && strength->write(material, 0.f) &&
        strength->write(material, 21.f) && !strength->write(material, -1.f) &&
        !strength->write(material, std::numeric_limits<float>::infinity()) &&
        !strength->write(material, std::numeric_limits<float>::quiet_NaN()) && material.emissiveStrength == 21.f,
        "invalid emission multiplier");
    for (auto id : {"clearcoat", "clearcoatRoughness"}) {
        const auto* field = materialParameter(id);
        require(field && std::get<float>(field->read(material)) == 0.f && field->write(material, .75f) &&
            !field->write(material, 1.01f) && !field->write(material, -.01f), "invalid clearcoat range");
    }
    const auto& packed = *materialParameter("map.metallicRoughness");
    require(!packed.appliesTo(material) && packed.domain == MaterialDomain::Data &&
        materialParameter("map.baseColor")->domain == MaterialDomain::SRGB, "bad slot metadata");
    const auto* ramp = materialParameter("map.toonRamp");
    const auto* face = materialParameter("map.toonFace");
    const auto* threshold = materialParameter("toon.threshold");
    require(ramp && face && threshold && !ramp->appliesTo(material) && !threshold->appliesTo(material),
        "Toon controls appeared on a Lit material");
    const auto checkSpecular = [&](bool expected) {
        require(materialParameter("specular")->appliesTo(material) == expected &&
            materialParameter("map.specular")->appliesTo(material) == expected &&
            !materialParameter("shininess")->appliesTo(material) &&
            !materialParameter("map.height")->appliesTo(material), "bad specular filter");
    };
    checkSpecular(false);
    material.workflow = MaterialWorkflow::MetallicRoughness;
    checkSpecular(false);
    require(packed.appliesTo(material), "packed map hidden");
    material.workflow = MaterialWorkflow::SpecularGlossiness;
    checkSpecular(true);
    material.shadingModel = ShadingModel::Toon;
    checkSpecular(false);
    material.workflow = MaterialWorkflow::MetallicRoughness;
    require(!packed.appliesTo(material) && materialParameter("baseColor")->appliesTo(material), "bad model filter");
    require(ramp->appliesTo(material) && face->appliesTo(material) && threshold->appliesTo(material) &&
        ramp->domain == MaterialDomain::Data && face->domain == MaterialDomain::Data &&
        threshold->write(material, .7f) && !threshold->write(material, 1.1f) &&
        material.toonThreshold == .7f, "invalid Toon parameter metadata or limits");
}

void verifyTextures() {
    MaterialOverrides edits;
    MaterialTexture original = std::make_shared<Sample>();
    require(edits.set("map.normal", original), "sampled 2D texture rejected");
    for (const auto& invalid : {std::make_shared<Sample>(TextureKind::Cube),
        std::make_shared<Sample>(TextureKind::ThreeD),
        std::make_shared<Sample>(TextureKind::TwoD, TextureUsage::ColorAttachment),
        std::make_shared<Sample>(TextureKind::TwoD, TextureUsage::Sampled, 4)}) {
        require(!edits.set("map.normal", invalid) && edits.resolve(Material{}).normalMap == original,
            "incompatible texture replaced original");
    }
    require(edits.set("map.normal", MaterialTexture{}) && !edits.resolve(Material{}).normalMap, "clear failed");
}

void verifyLegacyNaN() {
    Material base;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    base.roughness = nan;
    base.emissiveColor = {nan, .2f, .3f};
    Material old = base;
    auto inherited = MaterialOverrides::migrate(base, old, LegacyMaterialMode::Differences);
    require(!inherited.find("roughness") && !inherited.find("emissive"), "unchanged NaN became an override");
    auto snapshot = MaterialOverrides::migrate(base, old, LegacyMaterialMode::PreserveSnapshot);
    old.emissiveColor.g = .7f;
    auto changed = MaterialOverrides::migrate(base, old, LegacyMaterialMode::Differences);
    base.roughness = .5f;
    base.emissiveColor = {.1f, .4f, .6f};
    const auto result = inherited.resolve(base);
    const auto preserved = snapshot.resolve(base);
    const auto color = changed.resolve(base).emissiveColor;
    require(result.roughness == .5f && result.emissiveColor == base.emissiveColor &&
        std::isnan(preserved.roughness) && std::isnan(preserved.emissiveColor.r) &&
        std::isnan(color.r) && color.g == .7f && color.b == .3f, "legacy NaN masked a real change");
    require(!inherited.set("roughness", nan) && !inherited.set("emissive", old.emissiveColor),
        "new non-finite material value accepted");
}

void verifyOverrides() {
    Material base;
    MaterialOverrides edits;
    require(edits.set(std::string("roughness"), base.roughness) && edits.set("map.baseColor", MaterialTexture{}) &&
        edits.set("baseColor", glm::vec3(1, 0, 0)), "valid edits rejected");
    require(!edits.set("invalid", true) && !edits.set("roughness", true) && !edits.set("roughness", 2.f) &&
        !edits.set("baseColor", glm::vec3(std::numeric_limits<float>::quiet_NaN())) &&
        !edits.set("alphaMode", static_cast<MaterialAlphaMode>(99)), "invalid edits accepted");
    MaterialUV uv;
    uv.set = 2;
    require(!edits.set("uv.normal", uv), "invalid UV set accepted");
    uv.set = 1;
    uv.scale.y = std::numeric_limits<float>::infinity();
    require(!edits.set("uv.normal", uv), "invalid UV scale accepted");
    base.diffuseMap = std::make_shared<Sample>();
    base.roughness = .25f;
    base.opacity = .5f;
    const auto result = edits.resolve(base);
    require(!result.diffuseMap && result.roughness == 1 && result.opacity == .5f &&
        result.diffuseColor == glm::vec3(1, 0, 0), "explicit null, equal value or inheritance lost");
    require(edits.reset("roughness") && !edits.reset("roughness") && edits.resolve(base).roughness == .25f &&
        !edits.resolve(base).diffuseMap, "reset changed unrelated fields");

    Material old = base;
    old.diffuseMap.reset();
    old.refractiveIndex = 4.f;
    auto differences = MaterialOverrides::migrate(base, old, LegacyMaterialMode::Differences);
    auto snapshot = MaterialOverrides::migrate(base, old, LegacyMaterialMode::PreserveSnapshot);
    base.roughness = .75f;
    base.shadingModel = ShadingModel::Toon;
    require(!differences.find("roughness") && differences.resolve(base).roughness == .75f &&
        !differences.resolve(base).diffuseMap && differences.resolve(base).refractiveIndex == 4.f &&
        snapshot.resolve(base).roughness == .25f && snapshot.resolve(base).shadingModel == ShadingModel::Toon,
        "legacy migration changed authored values");
}
}

int main() try {
    verifySchema();
    verifyTextures();
    verifyOverrides();
    verifyLegacyNaN();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
