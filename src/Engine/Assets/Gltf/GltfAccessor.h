#pragma once

#include "GltfJson.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

NAMESPACE_START
namespace gltf {
std::size_t byteCount(View object, View key, std::size_t fallback = 0);
std::uint32_t littleEndian(View bytes);
std::string bufferUri(View quoted);
EncodedImage decodeBufferUri(View uri);
struct AnimationDecodeBudget {
    // 单个模型内累计计入轨道、片段和解码后的时间及浮点值。稀疏展开按最终大小计费。
    std::size_t remaining = 64 * 1024 * 1024;

    void charge(std::size_t count, std::size_t bytesPerItem) {
        check(count <= remaining / bytesPerItem, "glTF animation decode budget exceeded (64 MiB)");
        remaining -= count * bytesPerItem;
    }
};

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

std::vector<const ModelNodeAsset*> indexedGltfNodes(const ModelAsset& model, std::size_t sourceCount);
struct InfluenceKey {
    std::size_t ordinal;
    bool joints;
};
std::optional<InfluenceKey> influenceKey(View rawName);
}

NAMESPACE_END
