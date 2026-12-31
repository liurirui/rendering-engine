#include "GltfAccessor.h"
#include <charconv>
#include <filesystem>

NAMESPACE_START
namespace gltf {
std::size_t byteCount(View object, View key, std::size_t fallback) {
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
}

NAMESPACE_END
