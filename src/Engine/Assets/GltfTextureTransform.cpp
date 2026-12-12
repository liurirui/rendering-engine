#include "GltfTextureTransform.h"
#include <Base/Logger.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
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
constexpr View nodeTag = "gltf-node:";
std::string bufferUri(View quoted);

void check(bool valid) {
    if (!valid) throw std::invalid_argument("Invalid glTF source data");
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

std::optional<std::size_t> indexField(View object, View key, std::size_t count) {
    const auto value = field(object, key);
    if (value.empty()) return {};
    std::size_t index = 0;
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, index);
    check(parsed.ec == std::errc{} && parsed.ptr == end && index < count);
    return index;
}

bool hasExtraJointSets(View primitive) {
    const auto attributes = field(primitive, "attributes");
    if (attributes.empty()) return false;
    Cursor cursor(attributes);
    check(cursor.consume('{'));
    if (cursor.consume('}')) return false;
    do {
        const auto name = cursor.quoted();
        check(cursor.consume(':'));
        cursor.value();
        for (const View prefix : {"JOINTS_", "WEIGHTS_"}) {
            auto suffix = name;
            if (removeKeyPrefix(suffix, prefix) && !matches(suffix, "0")) return true;
        }
    } while (cursor.consume(','));
    check(cursor.consume('}'));
    return false;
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
        const bool escapedKeys = json.find("\\u") != View::npos;
        if (json.find("KHR_texture_transform") != View::npos || escapedKeys)
            materials = array(field(json, "materials"));

        std::vector<View> nodes;
        if (escapedKeys || json.find("\"targets\"") != View::npos || json.find("\"skins\"") != View::npos ||
            json.find("\"animations\"") != View::npos) {
            sourceMeshes = array(field(json, "meshes"));
            for (const auto mesh : sourceMeshes) for (const auto primitive : array(field(mesh, "primitives")))
                hasMorphs |= hasArrayItems(primitive, "targets");
        }
        // 随库 Assimp 用名称连接节点、关节与动画。先把 glTF 的节点索引写入解析副本，保住同名节点身份。
        if (hasMorphs || ((escapedKeys || json.find("\"skins\"") != View::npos || json.find("\"animations\"") != View::npos) &&
            (hasArrayItems(json, "skins") || hasArrayItems(json, "animations")))) {
            nodes = array(field(json, "nodes"));
            const auto skinCount = array(field(json, "skins")).size();
            std::vector<bool> extraJointSets;
            if (skinCount) for (const auto mesh : sourceMeshes) {
                const auto primitives = array(field(mesh, "primitives"));
                extraJointSets.push_back(std::any_of(primitives.begin(), primitives.end(), hasExtraJointSets));
            }
            for (const auto node : nodes) {
                const auto skin = indexField(node, "skin", skinCount);
                const auto mesh = indexField(node, "mesh", sourceMeshes.size());
                GltfNodeSource source{skin, mesh, skin && mesh && extraJointSets[*mesh]};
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
            // 动画由源通道读取，避免随库解析器把 morph 权重通道当成节点通道。
            replace(field(json, "animations"), "[]");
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
    check(quoted.size() >= 2 && quoted.front() == '"' && quoted.back() == '"');
    const auto text = quoted.substr(1, quoted.size() - 2);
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
        } else if (text[i] == '\\') {
            check(text.size() - i >= 2 && text[i + 1] == '/');
            result.push_back(text[++i]);
        } else result.push_back(text[i]);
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

// 本次导入借用主文件和外部缓冲的快照，内嵌 data URI 由读取器解码并持有。
class MorphAccessorReader {
public:
    MorphAccessorReader(const EncodedImage& source, const std::function<const EncodedImage&(const std::string&)>& read)
        : read_(read) {
        bool jsonOnly = false;
        const auto json = gltfJson(source, jsonOnly);
        buffers_ = array(field(json, "buffers"));
        views_ = array(field(json, "bufferViews"));
        accessors_ = array(field(json, "accessors"));
        const View bytes(reinterpret_cast<const char*>(source.data()), source.size());
        if (bytes.substr(0, 4) == "glTF" && !jsonOnly) {
            const auto offset = 20 + json.size();
            binary_ = bytes.substr(offset + 8, littleEndian(bytes.substr(offset, 4)));
        }
    }

    std::vector<glm::vec3> read(View target, View key, std::size_t count) {
        const auto index = indexField(target, key, accessors_.size());
        if (!index) return {};
        const auto accessor = accessors_[*index];
        check(field(accessor, "type") == "\"VEC3\"" && byteCount(accessor, "componentType") == 5126 &&
            byteCount(accessor, "count") == count);
        std::vector<glm::vec3> result(count, glm::vec3(0));
        if (indexField(accessor, "bufferView", views_.size())) {
            const auto items = itemsIn(accessor, count, 12, true);
            for (std::size_t i = 0; i < count; ++i) result[i] = readVector(items.item(i));
        }
        if (const auto sparse = field(accessor, "sparse"); !sparse.empty()) {
            const auto entries = byteCount(sparse, "count");
            const auto indices = field(sparse, "indices");
            const auto component = byteCount(indices, "componentType");
            const auto indexBytes = component == 5121 ? 1u : component == 5123 ? 2u : component == 5125 ? 4u : 0u;
            check(entries > 0 && entries <= count && indexBytes != 0);
            const auto slot = itemsIn(indices, entries, indexBytes, false);
            const auto values = itemsIn(field(sparse, "values"), entries, 12, false);
            std::size_t previous = 0;
            for (std::size_t i = 0; i < entries; ++i) {
                const auto vertex = littleEndian(slot.item(i));
                check(vertex < count && (i == 0 || vertex > previous));
                result[vertex] = readVector(values.item(i));
                previous = vertex;
            }
        }
        return result;
    }

private:
    struct Items {
        View bytes;
        std::size_t stride;
        std::size_t size;
        View item(std::size_t index) const { return bytes.substr(index * stride, size); }
    };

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
        check(begin <= bytes.size() && length <= bytes.size() - begin && offset <= length && stride >= size);
        const auto span = bytes.substr(begin + offset, length - offset);
        check(count == 0 || (span.size() >= size && count - 1 <= (span.size() - size) / stride));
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

    static glm::vec3 readVector(View bytes) {
        glm::vec3 result;
        for (int i = 0; i < 3; ++i) {
            const auto bits = littleEndian(bytes.substr(i * 4, 4));
            static_assert(sizeof(result[i]) == sizeof(bits), "glTF accessor values must use binary32");
            std::memcpy(&result[i], &bits, sizeof(bits));
            check(std::isfinite(result[i]));
        }
        return result;
    }

    const std::function<const EncodedImage&(const std::string&)>& read_;
    std::vector<View> buffers_;
    std::vector<View> views_;
    std::vector<View> accessors_;
    View binary_;
    std::map<std::size_t, EncodedImage> embedded_;
    std::map<std::size_t, View> loaded_;
};
}

bool GltfInput::readMorphTargets(const ModelAsset& model, const EncodedImage& bytes,
    const std::vector<std::size_t>& vertexCounts, const std::function<const EncodedImage&(const std::string&)>& readBuffer,
    std::vector<std::vector<MeshMorphTarget>>& targets) const {
    targets.resize(vertexCounts.size());
    if (!hasMorphs) return true;
    try {
        MorphAccessorReader reader(bytes, readBuffer);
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
                    target.positionDeltas = reader.read(authored[i], "POSITION", vertexCounts[index]);
                    target.normalDeltas = reader.read(authored[i], "NORMAL", vertexCounts[index]);
                    target.tangentDeltas = reader.read(authored[i], "TANGENT", vertexCounts[index]);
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
