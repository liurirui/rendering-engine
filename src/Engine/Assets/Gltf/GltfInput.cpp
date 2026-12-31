#include "GltfAccessor.h"
#include <Base/Logger.h>
#include <charconv>
#include <filesystem>
#include <set>

NAMESPACE_START

using namespace gltf;

namespace {
constexpr View nodeTag = "gltf-node:";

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
}

GltfInput::GltfInput() = default;
GltfInput::~GltfInput() = default;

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

NAMESPACE_END
