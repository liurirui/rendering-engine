#include "GltfJson.h"
#include <Base/Logger.h>
#include <charconv>
#include <cmath>
#include <limits>

NAMESPACE_START

using namespace gltf;

namespace {
glm::vec2 pairOfFloats(View text) {
    Cursor cursor(text);
    check(cursor.consume('['));
    const float x = number(cursor.value());
    check(cursor.consume(','));
    const float y = number(cursor.value());
    check(cursor.consume(']'));
    return {x, y};
}

View textureInfo(View material, TextureSlot slot) {
    if (slot == &Material::normalMap) return field(material, "normalTexture");
    if (slot == &Material::aoMap) return field(material, "occlusionTexture");
    if (slot == &Material::emissiveMap) return field(material, "emissiveTexture");
    const auto pbr = field(material, "pbrMetallicRoughness");
    if (slot == &Material::diffuseMap) return field(pbr, "baseColorTexture");
    if (slot == &Material::metallicRoughnessMap) return field(pbr, "metallicRoughnessTexture");
    return {};
}

void readEmissiveStrength(View material, View extensions, Material& target) {
    const auto extension = field(extensions, "KHR_materials_emissive_strength");
    if (extension.empty()) return;
    const auto value = field(extension, "emissiveStrength");
    const float strength = value.empty() ? 1.f : number(value);
    check(strength >= 0.f, "Invalid emissive strength");
    // 从源文件分别读取颜色和倍率，避免重复使用 Assimp 可能已放大的颜色。
    const auto factor = field(material, "emissiveFactor");
    const auto rgb = factor.empty() ? glm::vec3(0.f) : vectorComponents<3>(factor);
    check(glm::all(glm::greaterThanEqual(rgb, glm::vec3(0.f))) &&
        glm::all(glm::lessThanEqual(rgb, glm::vec3(1.f))), "Invalid emissive factor");
    target.emissiveColor = rgb;
    target.emissiveStrength = strength;
}

// 从源材质索引读取扩展。缺少纹理支持时保留标量，明确报告与源材质的差异。
void readClearcoat(View extensions, Material& target) {
    const auto coat = field(extensions, "KHR_materials_clearcoat");
    if (coat.empty()) return;
    const auto factor = [&](View key) {
        const auto text = field(coat, key);
        const float value = text.empty() ? 0.f : number(text);
        check(value >= 0.f && value <= 1.f, "Invalid clearcoat factor");
        return value;
    };
    target.clearcoat = factor("clearcoatFactor");
    target.clearcoatRoughness = factor("clearcoatRoughnessFactor");
    if (!field(coat, "clearcoatTexture").empty() || !field(coat, "clearcoatRoughnessTexture").empty() ||
        !field(coat, "clearcoatNormalTexture").empty())
        Logger::Warn("Clearcoat textures unsupported, using scalar factors. material=" + target.name);
}

void apply(MaterialUV& uv, View transform, bool flipUVs) {
    if (const auto set = field(transform, "texCoord"); !set.empty()) {
        unsigned index = 0;
        const auto end = set.data() + set.size();
        const auto result = std::from_chars(set.data(), end, index);
        check(result.ec == std::errc{} && result.ptr == end && index <= 1);
        uv.set = index;
    }
    if (const auto scale = field(transform, "scale"); !scale.empty()) uv.scale = pairOfFloats(scale);
    if (const auto offset = field(transform, "offset"); !offset.empty()) uv.offset = pairOfFloats(offset);
    if (const auto angle = field(transform, "rotation"); !angle.empty()) uv.rotation = number(angle);
    // Assimp 读取 glTF 时已翻转 V。关闭导入翻转后在 F(u,v)=(u,1-v) 坐标系中使用 F T F。
    if (!flipUVs) {
        uv.offset.x -= std::sin(uv.rotation) * uv.scale.y;
        uv.offset.y = 1.f - uv.offset.y - std::cos(uv.rotation) * uv.scale.y;
        uv.rotation = -uv.rotation;
        check(std::isfinite(uv.offset.x) && std::isfinite(uv.offset.y));
    }
}
}

bool GltfInput::applyMaterialExtensions(ModelImport& model, bool flipUVs) const {
    if (materials.empty()) return true;
    try {
        auto binding = model.bindings.begin();
        for (size_t i = 0; i < model.model->materials.size(); ++i) {
            auto& asset = *model.model->materials[i];
            if (asset.name.empty()) {
                // Assimp 添加的默认材质没有源索引，也不能有贴图绑定。
                check(binding == model.bindings.end() || binding->materialIndex != i);
                continue;
            }
            size_t index = 0;
            const auto end = asset.name.data() + asset.name.size();
            const auto parsed = std::from_chars(asset.name.data(), end, index);
            check(parsed.ec == std::errc{} && parsed.ptr != end && *parsed.ptr == ':' && index < materials.size());
            asset.name.erase(0, size_t(parsed.ptr - asset.name.data()) + 1);
            asset.material.name = asset.name;
            const auto material = materials[index];
            const auto extensions = field(material, "extensions");
            readClearcoat(extensions, asset.material);
            readEmissiveStrength(material, extensions, asset.material);
            while (binding != model.bindings.end() && binding->materialIndex == i) {
                const auto info = binding->legacyDiffuse
                    ? field(field(extensions, "KHR_materials_pbrSpecularGlossiness"), "diffuseTexture")
                    : textureInfo(material, binding->slot);
                const auto transform = field(field(info, "extensions"), "KHR_texture_transform");
                if (!transform.empty()) apply(binding->uv, transform, flipUVs);
                ++binding;
            }
        }
        return true;
    } catch (const std::invalid_argument&) {
        Logger::Error("Invalid glTF material extension or texture transform. model=" + model.model->sourcePath);
        return false;
    }
}

NAMESPACE_END
