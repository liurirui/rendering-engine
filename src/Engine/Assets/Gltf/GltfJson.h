#pragma once

#include "GltfInput.h"
#include <stdexcept>

NAMESPACE_START
namespace gltf {
using View = std::string_view;

inline void check(bool valid, const char* reason = "Invalid glTF source data") {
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

struct JsonMember {
    View name;
    View value;
};

bool removeKeyPrefix(View& name, View key);
bool matches(View name, View key);
JsonMember member(View object, View key);
View field(View object, View key);
std::vector<View> array(View list);
bool hasArrayItems(View object, View key);
std::size_t sourceIndex(View value, std::size_t count);
std::optional<std::size_t> indexField(View object, View key, std::size_t count);
float number(View text);
std::string jsonString(View quoted);
template<glm::length_t Count>
glm::vec<Count, float> vectorComponents(View text) {
    const auto entries = array(text);
    check(entries.size() == Count, "Invalid glTF vector component count");
    glm::vec<Count, float> result;
    for (glm::length_t i = 0; i < Count; ++i) result[i] = number(entries[i]);
    return result;
}
}

NAMESPACE_END
