#include "GltfTextureTransform.h"
#include <Base/Logger.h>
#include <charconv>
#include <cmath>
#include <stdexcept>
#include <string_view>

NAMESPACE_START

namespace {
std::string_view gltfJson(const EncodedImage& bytes, bool& useTextEntry) {
    if (bytes.empty()) return {};
    std::string_view data(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (data.substr(0, 4) == "glTF") {
        if (data.size() < 20 || data.substr(16, 4) != "JSON") return {};
        const auto word = [&](size_t i) {
            return unsigned(bytes[i]) | unsigned(bytes[i + 1]) << 8 |
                unsigned(bytes[i + 2]) << 16 | unsigned(bytes[i + 3]) << 24;
        };
        if (word(4) != 2 || word(8) != data.size() || word(12) > data.size() - 20 || word(12) % 4) return {};
        size_t offset = 20 + size_t(word(12));
        useTextEntry = true;
        while (offset < data.size()) {
            if (data.size() - offset < 8) return {};
            if (offset == 20 + size_t(word(12)) && data.substr(offset + 4, 4) == std::string_view("BIN\0", 4))
                useTextEntry = false;
            const auto length = word(offset);
            if (length % 4 || length > data.size() - offset - 8) return {};
            offset += 8 + size_t(length);
        }
        return data.substr(20, word(12));
    }
    if (data.substr(0, 3) == "\xef\xbb\xbf") data.remove_prefix(3);
    return data;
}

using View = std::string_view;

void check(bool valid) {
    if (!valid) throw std::invalid_argument("Invalid glTF texture transform");
}

// 只定位需要的对象和数组切片，不建立第二棵文档树。
class Cursor {
public:
    explicit Cursor(View data) : rest(data) {}
    char peek() {
        while (!rest.empty() && View(" \r\n\t").find(rest.front()) != View::npos) rest.remove_prefix(1);
        check(!rest.empty());
        return rest.front();
    }
    bool consume(char c) {
        if (peek() != c) return false;
        rest.remove_prefix(1);
        return true;
    }
    View quoted() {
        check(consume('"'));
        const auto start = rest;
        for (;;) {
            const auto i = rest.find_first_of("\"\\");
            check(i != View::npos);
            if (rest[i] == '"') {
                const auto result = start.substr(0, start.size() - rest.size() + i);
                rest.remove_prefix(i + 1);
                return result;
            }
            check(i + 1 < rest.size());
            rest.remove_prefix(i + 2);
        }
    }
    View value(unsigned depth = 0) {
        check(depth <= 96);
        const char first = peek();
        const auto start = rest;
        if (first == '"') quoted();
        else if (first == '{' || first == '[') {
            rest.remove_prefix(1);
            const char end = first == '{' ? '}' : ']';
            if (!consume(end)) {
                do {
                    if (first == '{') {
                        quoted();
                        check(consume(':'));
                    }
                    value(depth + 1);
                } while (consume(','));
                check(consume(end));
            }
        } else {
            const auto count = rest.find_first_of(",]} \r\n\t");
            check(count != 0);
            rest.remove_prefix(count == View::npos ? rest.size() : count);
        }
        return start.substr(0, start.size() - rest.size());
    }
private:
    View rest;
};

// glTF 的属性名均为 ASCII，也允许源文件用 JSON 的 Unicode 转义写出这些字符。
bool matches(View name, View key) {
    if (name == key) return true;
    for (char c : key) {
        if (name.empty()) return false;
        if (name.front() == c) name.remove_prefix(1);
        else {
            if (name.size() < 6 || name.substr(0, 2) != "\\u") return false;
            unsigned value = 0;
            auto result = std::from_chars(name.data() + 2, name.data() + 6, value, 16);
            if (result.ptr != name.data() + 6 || value != static_cast<unsigned>(c)) return false;
            name.remove_prefix(6);
        }
    }
    return name.empty();
}

View field(View object, View key) {
    if (object.empty()) return {};
    Cursor cursor(object);
    check(cursor.consume('{'));
    if (cursor.consume('}')) return {};
    do {
        const auto name = cursor.quoted();
        check(cursor.consume(':'));
        const auto value = cursor.value();
        if (matches(name, key)) return value;
    } while (cursor.consume(','));
    return {};
}

float number(View text) {
    float value = 0;
    const auto end = text.data() + text.size();
    auto result = std::from_chars(text.data(), end, value);
    check(result.ec == std::errc{} && result.ptr == end && std::isfinite(value));
    return value;
}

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

bool GltfInput::prepare(const EncodedImage& bytes) {
    try {
        const auto json = gltfJson(bytes, useTextEntry);
        if (json.empty()) return false;
        if (json.find("KHR_texture_transform") != View::npos || json.find("\\u") != View::npos) {
            const auto list = field(json, "materials");
            if (!list.empty()) {
                Cursor cursor(list);
                check(cursor.consume('['));
                if (!cursor.consume(']')) {
                    do {
                        materials.push_back(cursor.value());
                    } while (cursor.consume(','));
                    check(cursor.consume(']'));
                }
            }
        }
        if (materials.empty()) {
            if (useTextEntry) parserBytes.assign(json);
            return true;
        }
        // Assimp 按首次引用排序并省略未使用材质。在解析副本的名称前暂存源索引，
        // 恢复时不依赖用户名称或出现顺序。原始图源、依赖摘要与外部文件均不改变。
        const bool binary = !useTextEntry && bytes.size() >= 20 &&
            View(reinterpret_cast<const char*>(bytes.data()), 4) == "glTF";
        if (binary) parserBytes.assign(reinterpret_cast<const char*>(bytes.data()), 20);
        size_t copied = 0;
        for (size_t i = 0; i < materials.size(); ++i) {
            const auto object = materials[i];
            check(object.front() == '{');
            const auto name = field(object, "name");
            check(name.empty() || name.front() == '"');
            const auto position = size_t((name.empty() ? object.data() : name.data()) + 1 - json.data());
            parserBytes.append(json.substr(copied, position - copied));
            const auto prefix = std::to_string(i) + ":";
            if (name.empty()) {
                Cursor tail(object.substr(1));
                parserBytes += "\"name\":\"" + prefix + "\"";
                if (tail.peek() != '}') parserBytes += ',';
            } else parserBytes += prefix;
            copied = position;
        }
        parserBytes.append(json.substr(copied));
        if (binary) {
            // 修改的 JSON 块仍按四字节对齐，后续块及其内部相对偏移保持不变。
            while (parserBytes.size() % 4) parserBytes.push_back(' ');
            const auto jsonSize = parserBytes.size() - 20;
            const auto tail = 20 + json.size();
            parserBytes.append(reinterpret_cast<const char*>(bytes.data() + tail), bytes.size() - tail);
            check(parserBytes.size() <= UINT32_MAX);
            const auto writeWord = [&](size_t offset, size_t value) {
                for (unsigned i = 0; i < 4; ++i)
                    parserBytes[offset + i] = static_cast<char>(value >> (8 * i));
            };
            writeWord(8, parserBytes.size());
            writeWord(12, jsonSize);
        }
        return true;
    } catch (const std::invalid_argument&) {
        return false;
    }
}

bool GltfInput::applyTransforms(ModelImport& model, bool flipUVs) const {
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
            while (binding != model.bindings.end() && binding->materialIndex == i) {
                const auto info = binding->legacyDiffuse
                    ? field(field(field(material, "extensions"), "KHR_materials_pbrSpecularGlossiness"), "diffuseTexture")
                    : textureInfo(material, binding->slot);
                const auto transform = field(field(info, "extensions"), "KHR_texture_transform");
                if (!transform.empty()) apply(binding->uv, transform, flipUVs);
                ++binding;
            }
        }
        return true;
    } catch (const std::invalid_argument&) {
        Logger::Error("Invalid or unsupported KHR_texture_transform. model=" + model.model->sourcePath);
        return false;
    }
}

NAMESPACE_END
