#include "GltfJson.h"
#include <charconv>
#include <cmath>
#include <limits>

NAMESPACE_START
namespace gltf {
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
}

NAMESPACE_END
