#include "GltfTextureTransform.h"
#include <Base/Logger.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <set>
#include <stdexcept>
#include <string_view>
#include <tuple>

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
constexpr View nodeTag = "gltf-node:";
std::string bufferUri(View quoted);

void check(bool valid, const char* reason = "Invalid glTF source data") {
    if (!valid) throw std::invalid_argument(reason);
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
bool removeKeyPrefix(View& name, View key) {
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
    return true;
}

bool matches(View name, View key) {
    return removeKeyPrefix(name, key) && name.empty();
}

struct JsonMember {
    View name;
    View value;
};

JsonMember member(View object, View key) {
    if (object.empty()) return {};
    Cursor cursor(object);
    check(cursor.consume('{'));
    if (cursor.consume('}')) return {};
    do {
        const auto name = cursor.quoted();
        check(cursor.consume(':'));
        const auto value = cursor.value();
        if (matches(name, key)) return {name, value};
    } while (cursor.consume(','));
    return {};
}

View field(View object, View key) { return member(object, key).value; }

std::vector<View> array(View list) {
    std::vector<View> result;
    if (!list.empty()) {
        Cursor cursor(list);
        check(cursor.consume('['));
        if (!cursor.consume(']')) {
            do result.push_back(cursor.value()); while (cursor.consume(','));
            check(cursor.consume(']'));
        }
    }
    return result;
}

bool hasArrayItems(View object, View key) {
    const auto list = field(object, key);
    if (list.empty()) return false;
    Cursor cursor(list);
    check(cursor.consume('['));
    return !cursor.consume(']');
}

std::size_t sourceIndex(View value, std::size_t count) {
    std::size_t index = 0;
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, index);
    check(parsed.ec == std::errc{} && parsed.ptr == end && index < count);
    return index;
}

std::optional<std::size_t> indexField(View object, View key, std::size_t count) {
    const auto value = field(object, key);
    if (value.empty()) return {};
    return sourceIndex(value, count);
}

float number(View text) {
    float value = 0;
    const auto end = text.data() + text.size();
    auto result = std::from_chars(text.data(), end, value);
    check(result.ec == std::errc{} && result.ptr == end && std::isfinite(value));
    return value;
}

void appendUtf8(std::string& result, std::uint32_t point) {
    if (point < 128) {
        result += static_cast<char>(point);
        return;
    }
    const unsigned tails = point < 0x800 ? 1u : point < 0x10000 ? 2u : 3u;
    constexpr unsigned prefixes[] = {0, 0xc0, 0xe0, 0xf0};
    result += static_cast<char>(prefixes[tails] | (point >> (6 * tails)));
    for (unsigned i = tails; i > 0; --i)
        result += static_cast<char>(0x80 | ((point >> (6 * (i - 1))) & 63));
}

std::string jsonString(View quoted) {
    check(quoted.size() >= 2 && quoted.front() == '"' && quoted.back() == '"');
    quoted.remove_prefix(1);
    quoted.remove_suffix(1);
    std::string result;
    const auto unicode = [&] {
        check(quoted.size() >= 4);
        std::uint32_t point = 0;
        const auto end = quoted.data() + 4;
        const auto hex = std::from_chars(quoted.data(), end, point, 16);
        check(hex.ec == std::errc{} && hex.ptr == end);
        quoted.remove_prefix(4);
        return point;
    };
    while (!quoted.empty()) {
        const auto c = quoted.front();
        quoted.remove_prefix(1);
        if (c != '\\') {
            check(static_cast<unsigned char>(c) >= 32);
            result += c;
            continue;
        }
        check(!quoted.empty());
        const auto escape = quoted.front();
        quoted.remove_prefix(1);
        if (escape != 'u') {
            constexpr View encoded = "\"\\/bfnrt";
            constexpr View decoded = "\"\\/\b\f\n\r\t";
            const auto slot = encoded.find(escape);
            check(slot != View::npos);
            result += decoded[slot];
            continue;
        }
        auto point = unicode();
        if (point >= 0xd800 && point <= 0xdbff) {
            check(quoted.substr(0, 2) == "\\u");
            quoted.remove_prefix(2);
            const auto low = unicode();
            check(low >= 0xdc00 && low <= 0xdfff);
            point = 0x10000 + (point - 0xd800) * 1024 + low - 0xdc00;
        } else check(point < 0xdc00 || point > 0xdfff);
        appendUtf8(result, point);
    }
    return result;
}

struct InfluenceKey {
    std::size_t ordinal;
    bool joints;
};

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

std::string staticMeshAttributes(View attributes) {
    Cursor cursor(attributes);
    check(cursor.consume('{'));
    std::string result = "{";
    if (!cursor.consume('}')) {
        do {
            const auto name = cursor.quoted();
            check(cursor.consume(':'));
            const auto value = cursor.value();
            if (influenceKey(name)) continue;
            if (result.size() > 1) result += ',';
            result += '"';
            result.append(name);
            result += "\":";
            result.append(value);
        } while (cursor.consume(','));
        check(cursor.consume('}'));
    }
    result += '}';
    return result;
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

template<glm::length_t Count>
glm::vec<Count, float> vectorComponents(View text) {
    const auto entries = array(text);
    check(entries.size() == Count, "Invalid glTF vector component count");
    glm::vec<Count, float> result;
    for (glm::length_t i = 0; i < Count; ++i) result[i] = number(entries[i]);
    return result;
}

ModelNodeTrs readRestTrs(View node) {
    ModelNodeTrs rest;
    if (const auto translation = field(node, "translation"); !translation.empty())
        rest.translation = vectorComponents<3>(translation);
    if (const auto rotation = field(node, "rotation"); !rotation.empty()) {
        const auto q = vectorComponents<4>(rotation);
        check(glm::length(glm::dvec4(q)) > 0., "Zero glTF node rotation");
        rest.rotation = glm::quat(q.w, q.x, q.y, q.z);
    }
    if (const auto scale = field(node, "scale"); !scale.empty()) rest.scale = vectorComponents<3>(scale);
    return rest;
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

bool GltfInput::prepare(const EncodedImage& bytes, GltfBufferLoader readBuffer) {
    try {
        const auto json = gltfJson(bytes, useTextEntry);
        if (json.empty()) return false;
        const bool escapedKeys = json.find("\\u") != View::npos;
        if (escapedKeys || json.find("KHR_texture_transform") != View::npos ||
            json.find("KHR_materials_clearcoat") != View::npos ||
            json.find("KHR_materials_emissive_strength") != View::npos)
            materials = array(field(json, "materials"));

        const bool mayHaveSettings = json.find("\"renderEngine\"") != View::npos;
        std::vector<View> nodes;
        bool hasSkins = false;
        if (mayHaveSettings || escapedKeys || json.find("\"targets\"") != View::npos || json.find("\"skins\"") != View::npos ||
            json.find("\"animations\"") != View::npos) {
            hasSkins = hasArrayItems(json, "skins");
            hasAnimations = hasArrayItems(json, "animations");
            sourceMeshes = array(field(json, "meshes"));
            for (const auto mesh : sourceMeshes) for (const auto primitive : array(field(mesh, "primitives"))) {
                hasMorphs |= hasArrayItems(primitive, "targets");
                const auto extras = field(primitive, "extras");
                if (!extras.empty() && extras.front() == '{' && !field(extras, "renderEngine").empty())
                    hasMeshSettings = true;
            }
        }
        // 随库 Assimp 用名称连接节点、关节与动画。先把 glTF 的节点索引写入解析副本，保住同名节点身份。
        if (hasMeshSettings || hasMorphs || hasSkins || hasAnimations) {
            accessors_ = std::make_unique<GltfAccessorReader>(bytes, json, useTextEntry, std::move(readBuffer));
            nodes = array(field(json, "nodes"));
            const auto skinCount = array(field(json, "skins")).size();
            for (const auto node : nodes) {
                const auto skin = indexField(node, "skin", skinCount);
                const auto mesh = indexField(node, "mesh", sourceMeshes.size());
                GltfNodeSource source{skin, mesh};
                if (hasAnimations && field(node, "matrix").empty()) source.restTrs = readRestTrs(node);
                if (const auto weights = field(node, "weights"); !weights.empty()) {
                    check(hasMorphs && bool(mesh));
                    auto& values = source.morphWeightOverrides.emplace();
                    for (const auto weight : array(weights)) values.push_back(number(weight));
                    check(!values.empty());
                }
                sourceNodes.push_back(std::move(source));
            }
        }
        if (materials.empty() && nodes.empty()) {
            if (useTextEntry) parserBytes.assign(json);
            return true;
        }

        // Assimp 也会按首次引用排序材质。两个索引标记共用一次 JSON 改写，原始依赖仍按原字节计算。
        struct ParseEdit {
            std::size_t offset;
            std::size_t length;
            std::string text;
        };
        std::vector<ParseEdit> edits;
        const auto addPrefixes = [&](const std::vector<View>& objects, View tag, View generatedName) {
            for (std::size_t i = 0; i < objects.size(); ++i) {
                const auto object = objects[i];
                check(object.front() == '{');
                const auto name = field(object, "name");
                check(name.empty() || name.front() == '"');
                const auto offset = std::size_t((name.empty() ? object.data() : name.data()) + 1 - json.data());
                const auto index = std::to_string(i);
                std::string prefix = std::string(tag) + index + ':';
                if (name.empty()) {
                    Cursor tail(object.substr(1));
                    prefix = "\"name\":\"" + prefix + std::string(generatedName) +
                        (generatedName.empty() ? std::string{} : index) + '"';
                    if (tail.peek() != '}') prefix += ',';
                }
                edits.push_back({offset, 0, std::move(prefix)});
            }
        };
        addPrefixes(materials, {}, {});
        addPrefixes(nodes, nodeTag, "nodes_");
        const auto replace = [&](View value, std::string replacement) {
            if (!value.empty()) edits.push_back({std::size_t(value.data() - json.data()), value.size(), std::move(replacement)});
        };
        if (hasMorphs) {
            // Morph 从原始 accessor 读取。随库 Assimp 读取无密集数据的稀疏目标会崩溃，解析副本仅保留主网格。
            for (const auto mesh : sourceMeshes) {
                replace(field(mesh, "weights"), "[]");
                for (const auto primitive : array(field(mesh, "primitives"))) replace(field(primitive, "targets"), "[]");
            }
            for (const auto node : nodes) replace(field(node, "weights"), "[]");
        }
        if (hasAnimations) {
            // 源采样器提供秒数、插值和权重轨，避免随库解析器重写已有通道。
            replace(field(json, "animations"), "[]");
        }
        if (hasSkins) {
            // 原生读取器需要原始关节集。解析副本只交给 Assimp 主网格属性，避免其覆盖追加权重集。
            replace(field(json, "skins"), "[]");
            for (const auto node : nodes) replace(member(node, "skin").name, "_rte_source_skin");
            for (const auto mesh : sourceMeshes) for (const auto primitive : array(field(mesh, "primitives"))) {
                const auto attributes = field(primitive, "attributes");
                if (!attributes.empty()) replace(attributes, staticMeshAttributes(attributes));
            }
        }
        if (hasMorphs || hasAnimations || hasSkins) {
            for (const auto buffer : array(field(json, "buffers"))) {
                const auto uri = field(buffer, "uri");
                if (uri.substr(0, 6) == "\"data:" || uri.find('%') == View::npos) continue;
                auto quoted = std::string(1, '"');
                for (const auto c : bufferUri(uri)) {
                    check(static_cast<unsigned char>(c) >= 32);
                    if (c == '\\' || c == '"') quoted += '\\';
                    quoted += c;
                }
                quoted += '"';
                replace(uri, std::move(quoted));
            }
        }
        std::sort(edits.begin(), edits.end(), [](const auto& a, const auto& b) { return a.offset < b.offset; });

        const bool binary = !useTextEntry && bytes.size() >= 20 &&
            View(reinterpret_cast<const char*>(bytes.data()), 4) == "glTF";
        if (binary) parserBytes.assign(reinterpret_cast<const char*>(bytes.data()), 20);
        size_t copied = 0;
        for (const auto& edit : edits) {
            check(edit.offset >= copied);
            parserBytes.append(json.substr(copied, edit.offset - copied));
            parserBytes += edit.text;
            copied = edit.offset + edit.length;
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

GltfNodeName GltfInput::nodeName(std::string_view importedName) const {
    if (sourceNodes.empty() || importedName.substr(0, nodeTag.size()) != nodeTag) return {importedName, {}};
    const auto start = importedName.data() + nodeTag.size();
    const auto end = importedName.data() + importedName.size();
    std::size_t index = 0;
    const auto parsed = std::from_chars(start, end, index);
    if (parsed.ec != std::errc{} || parsed.ptr == end || *parsed.ptr != ':' || index >= sourceNodes.size())
        return {importedName, {}};
    return {importedName.substr(std::size_t(parsed.ptr - importedName.data()) + 1), index};
}

namespace {
std::size_t byteCount(View object, View key, std::size_t fallback = 0) {
    return indexField(object, key, (std::numeric_limits<std::size_t>::max)()).value_or(fallback);
}

std::uint32_t littleEndian(View bytes) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i)
        value |= std::uint32_t(static_cast<unsigned char>(bytes[i])) << (i * 8);
    return value;
}

std::string bufferUri(View quoted) {
    const auto text = jsonString(quoted);
    std::string result;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%') {
            check(text.size() - i >= 3);
            unsigned value = 0;
            const auto end = text.data() + i + 3;
            const auto hex = std::from_chars(text.data() + i + 1, end, value, 16);
            check(hex.ec == std::errc{} && hex.ptr == end && value != 0);
            result.push_back(static_cast<char>(value));
            i += 2;
        } else {
            check(static_cast<unsigned char>(text[i]) >= 32);
            result.push_back(text[i]);
        }
    }
    return result;
}

EncodedImage decodeBufferUri(View uri) {
    constexpr View alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const auto comma = uri.find(',');
    check(comma != View::npos && comma >= 7 && uri.substr(comma - 7, 7) == ";base64");
    const auto encoded = uri.substr(comma + 1);
    check(encoded.size() % 4 == 0);
    EncodedImage bytes;
    bytes.reserve(encoded.size() / 4 * 3);
    for (std::size_t i = 0; i < encoded.size(); i += 4) {
        std::uint32_t bits = 0;
        const auto digits = (encoded[i + 2] == '=') ? 2u : (encoded[i + 3] == '=' ? 3u : 4u);
        check(digits == 4 || (i + 4 == encoded.size() && encoded[i + 3] == '='));
        for (unsigned j = 0; j < digits; ++j) {
            const auto value = alphabet.find(encoded[i + j]);
            check(value != View::npos);
            bits |= static_cast<std::uint32_t>(value) << (18 - 6 * j);
        }
        for (unsigned j = 0; j + 1 < digits; ++j)
            bytes.push_back(static_cast<unsigned char>(bits >> (16 - 8 * j)));
    }
    return bytes;
}

struct AnimationDecodeBudget {
    // 单个模型内累计计入轨道、片段和解码后的时间及浮点值。稀疏展开按最终大小计费。
    std::size_t remaining = 64 * 1024 * 1024;

    void charge(std::size_t count, std::size_t bytesPerItem) {
        check(count <= remaining / bytesPerItem, "glTF animation decode budget exceeded (64 MiB)");
        remaining -= count * bytesPerItem;
    }
};

}

// 本次导入借用主文件和外部缓冲的快照，内嵌 data URI 由读取器解码并持有。
class GltfAccessorReader {
public:
    GltfAccessorReader(const EncodedImage& source, View json, bool jsonOnly, GltfBufferLoader read)
        : json_(json), read_(std::move(read)) {
        buffers_ = array(field(json, "buffers"));
        views_ = array(field(json, "bufferViews"));
        accessors_ = array(field(json, "accessors"));
        const View bytes(reinterpret_cast<const char*>(source.data()), source.size());
        if (bytes.substr(0, 4) == "glTF" && !jsonOnly) {
            const auto offset = 20 + json.size();
            binary_ = bytes.substr(offset + 8, littleEndian(bytes.substr(offset, 4)));
        }
    }

    View json() const { return json_; }

    std::vector<glm::vec3> readMorph(View target, View key, std::size_t count) {
        const auto index = indexField(target, key, accessors_.size());
        if (!index) return {};
        const auto accessor = accessors_[*index];
        check(field(accessor, "type") == "\"VEC3\"" && byteCount(accessor, "componentType") == 5126 &&
            byteCount(accessor, "count") == count);
        const auto storage = validateStorage(accessor, count, 12);
        std::vector<glm::vec3> result(count, glm::vec3(0));
        readItems(storage, count, [&](std::size_t i, View entry) {
            for (int j = 0; j < 3; ++j) result[i][j] = scalar(entry.substr(j * 4, 4), 5126);
        });
        return result;
    }

    // 低精度索引与首级共用同一组顶点，首级仍是标准 glTF 图元，可由其他查看器直接读取。
    void appendLod(View level, MeshAsset& mesh, MeshPrimitive& part) {
        const auto index = indexField(level, "indices", accessors_.size());
        check(bool(index));
        const auto accessor = accessors_[*index];
        const auto component = byteCount(accessor, "componentType");
        const auto count = byteCount(accessor, "count");
        const auto first = mesh.indices.size();
        check(field(accessor, "type") == "\"SCALAR\"" && field(accessor, "normalized") != "true" &&
            (component == 5121 || component == 5123 || component == 5125));
        check(count > 0 && count % 3 == 0 && count < part.levels.back().range.indexCount &&
            first <= UINT32_MAX - count && field(accessor, "sparse").empty(), "Invalid LOD index range");
        const auto encodedError = field(level, "error");
        check(!encodedError.empty());
        const auto error = number(encodedError);
        check(error >= part.levels.back().geometricError && std::isfinite(error), "Invalid LOD error");
        const auto width = component == 5121 ? 1u : component == 5123 ? 2u : 4u;
        const auto storage = validateStorage(accessor, count, width);
        check(!field(accessor, "bufferView").empty());
        readItems(storage, count, [&](std::size_t, View item) {
            const auto vertex = littleEndian(item);
            check(vertex < mesh.vertices.size(), "Invalid LOD vertex");
            mesh.indices.push_back(vertex);
        });
        MeshLevel lod;
        lod.range = {static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(count)};
        lod.geometricError = error;
        part.levels.push_back(lod);
    }

    std::size_t elementCount(View sampler, View key) const {
        const auto index = indexField(sampler, key, accessors_.size());
        check(bool(index));
        return byteCount(accessors_[*index], "count");
    }

    template<class Value>
    std::vector<Value> readTrack(View sampler, View key, View type, std::size_t count, std::size_t width,
        bool allowNormalized, AnimationDecodeBudget& budget) {
        const auto index = indexField(sampler, key, accessors_.size());
        check(bool(index));
        const auto accessor = accessors_[*index];
        const auto component = byteCount(accessor, "componentType");
        const auto normalized = field(accessor, "normalized") == "true";
        std::size_t componentSize = 0;
        if (component == 5126 && !normalized) componentSize = 4;
        else if (allowNormalized && normalized) {
            if (component == 5120 || component == 5121) componentSize = 1;
            if (component == 5122 || component == 5123) componentSize = 2;
        }
        check(componentSize != 0 && field(accessor, "type") == type && byteCount(accessor, "count") == count &&
            width > 0 && count <= std::vector<Value>{}.max_size() / width);
        const auto storage = validateStorage(accessor, count, componentSize * width);
        budget.charge(count * width, sizeof(Value));
        std::vector<Value> result(count * width, Value{});
        readItems(storage, count, [&](std::size_t i, View entry) {
            for (std::size_t j = 0; j < width; ++j)
                result[i * width + j] = scalar(entry.substr(j * componentSize, componentSize), component);
        });
        return result;
    }

    void appendJointSet(std::size_t jointIndex, std::size_t weightIndex, std::vector<std::vector<JointInfluence>>& vertices) {
        const auto count = vertices.size();
        check(jointIndex < accessors_.size() && weightIndex < accessors_.size(), "Invalid glTF skin accessor index");
        const auto jointAccessor = accessors_[jointIndex];
        const auto weightAccessor = accessors_[weightIndex];
        check(field(jointAccessor, "type") == "\"VEC4\"" && field(weightAccessor, "type") == "\"VEC4\"" &&
            byteCount(jointAccessor, "count") == count && byteCount(weightAccessor, "count") == count,
            "glTF skin accessors do not match the primitive vertex count");
        const auto jointType = byteCount(jointAccessor, "componentType");
        const auto weightType = byteCount(weightAccessor, "componentType");
        const bool normalized = field(weightAccessor, "normalized") == "true";
        const auto jointBytes = jointType == 5121 ? 1u : jointType == 5123 ? 2u : 0u;
        const auto weightBytes = normalized ? (weightType == 5121 ? 1u : weightType == 5123 ? 2u : 0u)
                                           : (weightType == 5126 ? 4u : 0u);
        check(jointBytes != 0 && field(jointAccessor, "normalized") != "true" && weightBytes != 0,
            "Unsupported glTF joint or weight component type");
        const auto jointStorage = validateStorage(jointAccessor, count, 4 * jointBytes);
        const auto weightStorage = validateStorage(weightAccessor, count, 4 * weightBytes);
        const auto encoding = weightType == 5121 ? JointWeightEncoding::UNorm8
            : weightType == 5123 ? JointWeightEncoding::UNorm16 : JointWeightEncoding::Float;
        std::vector<std::array<std::uint16_t, 4>> joints(count);
        std::vector<std::array<float, 4>> weights(count);
        readItems(jointStorage, count, [&](std::size_t i, View entry) {
            for (std::size_t j = 0; j < 4; ++j)
                joints[i][j] = static_cast<std::uint16_t>(littleEndian(entry.substr(j * jointBytes, jointBytes)));
        });
        readItems(weightStorage, count, [&](std::size_t i, View entry) {
            for (std::size_t j = 0; j < 4; ++j) {
                const auto component = entry.substr(j * weightBytes, weightBytes);
                weights[i][j] = encoding == JointWeightEncoding::Float
                    ? scalar(component, weightType, true) : static_cast<float>(littleEndian(component));
            }
        });
        for (std::size_t i = 0; i < count; ++i) for (std::size_t j = 0; j < 4; ++j) {
            if (std::isfinite(weights[i][j]) && weights[i][j] > 0.f)
                vertices[i].push_back({joints[i][j], weights[i][j], encoding});
        }
    }

    std::vector<glm::mat4> readInverseBinds(View skin, std::size_t count) {
        const auto index = indexField(skin, "inverseBindMatrices", accessors_.size());
        if (!index) return std::vector<glm::mat4>(count, glm::mat4(1));
        const auto accessor = accessors_[*index];
        check(field(accessor, "type") == "\"MAT4\"" && byteCount(accessor, "componentType") == 5126 &&
            field(accessor, "normalized") != "true" && byteCount(accessor, "count") >= count,
            "Invalid glTF inverse-bind accessor");
        const auto available = byteCount(accessor, "count");
        const auto storage = validateStorage(accessor, available, 64);
        std::vector<glm::mat4> matrices(count, glm::mat4(0));
        readItems(storage, available, [&](std::size_t i, View entry) {
            if (i >= count) return;
            for (int column = 0; column < 4; ++column) for (int row = 0; row < 4; ++row)
                matrices[i][column][row] = scalar(entry.substr((column * 4 + row) * 4, 4), 5126);
        });
        return matrices;
    }

private:
    struct Items {
        View bytes;
        std::size_t stride;
        std::size_t size;
        View item(std::size_t index) const { return bytes.substr(index * stride, size); }
    };

    struct SparseItems {
        std::size_t count;
        Items indices;
        Items values;
    };

    struct Storage {
        std::optional<Items> dense;
        std::optional<SparseItems> sparse;
    };

    Storage validateStorage(View accessor, std::size_t count, std::size_t elementSize) {
        Storage result;
        if (indexField(accessor, "bufferView", views_.size()))
            result.dense = itemsIn(accessor, count, elementSize, true);
        if (const auto sparse = field(accessor, "sparse"); !sparse.empty()) {
            const auto entries = byteCount(sparse, "count");
            const auto indices = field(sparse, "indices");
            const auto component = byteCount(indices, "componentType");
            const auto indexBytes = component == 5121 ? 1u : component == 5123 ? 2u : component == 5125 ? 4u : 0u;
            check(entries > 0 && entries <= count && indexBytes != 0, "Invalid glTF sparse accessor count or index type");
            const auto indexItems = itemsIn(indices, entries, indexBytes, false);
            const auto values = itemsIn(field(sparse, "values"), entries, elementSize, false);
            std::size_t previous = 0;
            for (std::size_t i = 0; i < entries; ++i) {
                const auto index = littleEndian(indexItems.item(i));
                check(index < count && (i == 0 || index > previous), "Invalid glTF sparse accessor index");
                previous = index;
            }
            result.sparse = SparseItems{entries, indexItems, values};
        }
        return result;
    }

    template<class ReadItem>
    void readItems(const Storage& storage, std::size_t count, ReadItem readItem) {
        if (storage.dense)
            for (std::size_t i = 0; i < count; ++i) readItem(i, storage.dense->item(i));
        if (storage.sparse) {
            const auto& sparse = *storage.sparse;
            for (std::size_t i = 0; i < sparse.count; ++i)
                readItem(littleEndian(sparse.indices.item(i)), sparse.values.item(i));
        }
    }

    Items itemsIn(View accessor, std::size_t count, std::size_t size, bool allowStride) {
        const auto index = indexField(accessor, "bufferView", views_.size());
        check(bool(index));
        const auto view = views_[*index];
        const auto bufferIndex = indexField(view, "buffer", buffers_.size());
        check(bool(bufferIndex));
        const auto bytes = buffer(*bufferIndex);
        const auto begin = byteCount(view, "byteOffset");
        const auto length = byteCount(view, "byteLength");
        const auto offset = byteCount(accessor, "byteOffset");
        const auto stride = allowStride ? byteCount(view, "byteStride", size) : size;
        check(begin <= bytes.size() && length <= bytes.size() - begin && offset <= length && stride >= size,
            "Invalid glTF accessor buffer view or stride");
        const auto span = bytes.substr(begin + offset, length - offset);
        check(count == 0 || (span.size() >= size && count - 1 <= (span.size() - size) / stride),
            "glTF accessor exceeds its buffer view");
        return {span, stride, size};
    }

    View buffer(std::size_t index) {
        const auto [cached, added] = loaded_.try_emplace(index);
        if (!added) return cached->second;
        const auto description = buffers_[index];
        if (const auto uri = field(description, "uri"); !uri.empty()) {
            const auto path = bufferUri(uri);
            const EncodedImage* owned = nullptr;
            if (View(path).substr(0, 5) == "data:")
                owned = &embedded_.emplace(index, decodeBufferUri(path)).first->second;
            else {
                check(!path.empty() && path.find(':') == std::string::npos && !std::filesystem::path(path).has_root_path());
                owned = &read_(path);
            }
            cached->second = View(reinterpret_cast<const char*>(owned->data()), owned->size());
        } else {
            check(index == 0 && !binary_.empty());
            cached->second = binary_;
        }
        const auto length = byteCount(description, "byteLength");
        check(length != 0 && length <= cached->second.size());
        cached->second = cached->second.substr(0, length);
        return cached->second;
    }

    static float scalar(View bytes, std::size_t component, bool allowNonFinite = false) {
        const auto bits = littleEndian(bytes);
        switch (component) {
        case 5120: return (std::max)((bits > 127 ? int(bits) - 256 : int(bits)) / 127.f, -1.f);
        case 5121: return bits / 255.f;
        case 5122: return (std::max)((bits > 32767 ? int(bits) - 65536 : int(bits)) / 32767.f, -1.f);
        case 5123: return bits / 65535.f;
        default:
            float result;
            static_assert(sizeof(result) == sizeof(bits), "glTF accessor values must use binary32");
            std::memcpy(&result, &bits, sizeof(bits));
            check(allowNonFinite || std::isfinite(result));
            return result;
        }
    }

    View json_;
    GltfBufferLoader read_;
    std::vector<View> buffers_;
    std::vector<View> views_;
    std::vector<View> accessors_;
    View binary_;
    std::map<std::size_t, EncodedImage> embedded_;
    std::map<std::size_t, View> loaded_;
};

GltfInput::GltfInput() = default;
GltfInput::~GltfInput() = default;

namespace {
std::vector<const ModelNodeAsset*> indexedGltfNodes(const ModelAsset& model, std::size_t sourceCount) {
    std::vector<const ModelNodeAsset*> activeNodes(sourceCount);
    for (const auto& node : model.nodes) {
        if (!node->gltfNodeIndex) continue;
        const auto index = *node->gltfNodeIndex;
        check(!activeNodes.at(index), "Duplicate source glTF node in the imported tree");
        activeNodes[index] = node.get();
    }
    return activeNodes;
}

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

namespace {
AnimationProperty animatedProperty(View path) {
    check(path.size() > 1 && path.front() == '"' && path.back() == '"');
    path = path.substr(1, path.size() - 2);
    if (matches(path, "translation")) return AnimationProperty::Translation;
    if (matches(path, "rotation")) return AnimationProperty::Rotation;
    if (matches(path, "scale")) return AnimationProperty::Scale;
    if (matches(path, "weights")) return AnimationProperty::MorphWeights;
    throw std::invalid_argument("Unsupported glTF animation target path");
}

AnimationInterpolation interpolationOf(View sampler) {
    const auto encoded = field(sampler, "interpolation");
    const auto name = encoded.empty() ? std::string("LINEAR") : jsonString(encoded);
    if (name == "STEP") return AnimationInterpolation::Step;
    if (name == "LINEAR") return AnimationInterpolation::Linear;
    if (name == "CUBICSPLINE") return AnimationInterpolation::CubicSpline;
    throw std::invalid_argument("Unsupported glTF animation interpolation");
}

std::size_t morphWeightCount(const ModelAsset& model, const ModelNodeAsset& node) {
    std::size_t count = 0;
    for (const auto index : node.meshIndices) {
        const auto& shape = model.meshes.at(index)->deformation;
        check(shape && !shape->morphTargets.empty() && (count == 0 || count == shape->morphTargets.size()));
        count = shape->morphTargets.size();
    }
    check(count != 0);
    return count;
}

ModelAnimationTrack readAnimationTrack(GltfAccessorReader& reader, const ModelAsset& model,
    const ModelNodeAsset& node, View sampler, AnimationProperty property, AnimationDecodeBudget& budget) {
    budget.charge(1, sizeof(ModelAnimationTrack));
    ModelAnimationTrack track;
    track.node = node.index;
    track.property = property;
    track.interpolation = interpolationOf(sampler);
    const bool weights = property == AnimationProperty::MorphWeights;
    const bool rotation = property == AnimationProperty::Rotation;
    track.components = weights ? morphWeightCount(model, node) : rotation ? 4 : 3;
    const auto inputCount = reader.elementCount(sampler, "input");
    const auto entriesPerKey = track.interpolation == AnimationInterpolation::CubicSpline ? 3u : 1u;
    check(inputCount > 0 && (entriesPerKey == 1 || inputCount >= 2));
    track.seconds = reader.readTrack<double>(sampler, "input", "\"SCALAR\"", inputCount, 1, false, budget);
    check(track.seconds.front() >= 0. && std::adjacent_find(track.seconds.begin(), track.seconds.end(),
        std::greater_equal<double>{}) == track.seconds.end(), "glTF animation times must be increasing and non-negative");

    // 权重轨每个键对每个目标各存一个标量，其他属性每键存一个向量。样条额外存入、出切线。
    const auto countFactor = weights ? track.components : 1;
    check(inputCount <= (std::numeric_limits<std::size_t>::max)() / entriesPerKey / countFactor);
    const auto outputCount = inputCount * entriesPerKey * countFactor;
    const View type = weights ? "\"SCALAR\"" : rotation ? "\"VEC4\"" : "\"VEC3\"";
    track.values = reader.readTrack<float>(sampler, "output", type, outputCount, weights ? 1 : track.components,
        weights || rotation, budget);
    return track;
}
}

bool GltfInput::readAnimations(ModelAsset& model) const {
    if (!hasAnimations) return true;
    try {
        auto& reader = *accessors_;
        AnimationDecodeBudget budget;
        const auto activeNodes = indexedGltfNodes(model, sourceNodes.size());
        for (const auto animation : array(field(reader.json(), "animations"))) {
            ModelAnimationClip clip;
            if (const auto name = field(animation, "name"); !name.empty()) clip.name = jsonString(name);
            const auto samplers = array(field(animation, "samplers"));
            std::set<std::pair<ModelNodeIndex, AnimationProperty>> used;
            for (const auto channel : array(field(animation, "channels"))) {
                const auto target = field(channel, "target");
                const auto targetIndex = indexField(target, "node", activeNodes.size());
                if (!targetIndex) {
                    if (!field(target, "extensions").empty())
                        Logger::Warn("Unsupported glTF animation target extension. path=" + model.sourcePath);
                    continue;
                }
                const auto* node = activeNodes[*targetIndex];
                if (!node) continue;
                check(bool(node->sourceRestTrs), "Animated glTF node must use TRS instead of matrix");
                const auto property = animatedProperty(field(target, "path"));
                check(used.emplace(node->index, property).second);
                const auto sampler = indexField(channel, "sampler", samplers.size());
                check(bool(sampler));
                auto track = readAnimationTrack(reader, model, *node, samplers[*sampler], property, budget);
                clip.durationSeconds = (std::max)(clip.durationSeconds, track.seconds.back());
                clip.tracks.push_back(std::move(track));
            }
            if (!clip.tracks.empty()) {
                budget.charge(1, sizeof(ModelAnimationClip));
                budget.charge(clip.name.size(), sizeof(char));
                model.animations.push_back(std::move(clip));
            }
        }
        return true;
    } catch (const std::invalid_argument& error) {
        Logger::Error("Cannot import glTF animation. path=" + model.sourcePath + ", reason=" + error.what());
        return false;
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
