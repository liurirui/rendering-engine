#pragma once

#include <Base/Constants.h>
#include <charconv>
#include <iomanip>
#include <istream>
#include <stdexcept>
#include <string>
#include <string_view>

NAMESPACE_START

namespace project_text {
inline void check(bool ok) {
    if (!ok) throw std::invalid_argument("Invalid project field");
}

inline bool validId(const std::string& id) {
    return !id.empty() && id.size() <= 65536 && id.find_first_of("\n\r") == std::string::npos &&
        id.find(char(0)) == std::string::npos;
}

inline std::string quotedId(std::istream& in) {
    std::string id;
    in >> std::ws;
    check(in.peek() == '"' && (in >> std::quoted(id)) && validId(id));
    return id;
}

// 完整解析一个十进制字段。拒绝部分成功、越界及无符号数前的负号。
template<class T>
T parse(const std::string& token) {
    T value{};
    const auto end = token.data() + token.size();
    const auto result = std::from_chars(token.data(), end, value);
    check(result.ec == std::errc{} && result.ptr == end);
    return value;
}

template<class T = std::size_t>
T number(std::istream& in) {
    std::string token;
    check(bool(in >> token));
    return parse<T>(token);
}

inline void expect(std::istream& in, std::string_view expected) {
    std::string token;
    check((in >> token) && token == expected);
}

}

NAMESPACE_END
