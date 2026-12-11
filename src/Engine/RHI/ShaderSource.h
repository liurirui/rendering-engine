#pragma once

#include <Base/Constants.h>
#include <string_view>

NAMESPACE_START

namespace glsl_source {

inline std::size_t lineEndingEnd(std::string_view source, std::size_t newline) {
    if (source[newline] == '\r' && newline + 1 < source.size() && source[newline + 1] == '\n') return newline + 2;
    return newline + 1;
}

inline std::size_t countLineBreaks(std::string_view source) {
    std::size_t lines = 0;
    for (auto position = source.find_first_of("\r\n"); position != std::string_view::npos;
        position = source.find_first_of("\r\n", lineEndingEnd(source, position))) ++lines;
    return lines;
}

inline std::size_t logicalLineEnd(std::string_view source, std::size_t start) {
    for (auto newline = source.find_first_of("\r\n", start); newline != std::string_view::npos;
        newline = source.find_first_of("\r\n", start)) {
        const auto next = lineEndingEnd(source, newline);
        if (newline == 0 || source[newline - 1] != '\\') return next;
        start = next;
    }
    return source.size();
}

inline std::size_t blockCommentEnd(std::string_view source, std::size_t start) {
    const auto end = source.find("*/", start + 2);
    return end == std::string_view::npos ? source.size() : end + 2;
}

// 返回版本指令之后的插入位置。行尾包含 CRLF 时，位置在整个行尾之后。
inline std::size_t versionDirectiveEnd(std::string_view source) {
    std::size_t start = 0;
    for (;;) {
        start = source.find_first_not_of(" \t\r\n\v\f", start);
        if (start == std::string_view::npos) return start;
        if (source.substr(start, 2) == "//") start = logicalLineEnd(source, start);
        else if (source.substr(start, 2) == "/*") start = blockCommentEnd(source, start);
        else break;
    }
    if (source[start] != '#') return std::string_view::npos;

    start = source.find_first_not_of(" \t", start + 1);
    while (start != std::string_view::npos && source.substr(start, 2) == "/*") {
        start = source.find_first_not_of(" \t", blockCommentEnd(source, start));
    }
    if (start == std::string_view::npos || source.substr(start, 7) != "version") return std::string_view::npos;
    start += 7;
    if (start < source.size() && std::string_view(" \t\r\n/\\").find(source[start]) == std::string_view::npos) {
        return std::string_view::npos;
    }

    // 版本行也可带注释。跳过块注释内部的换行，避免把要插入的内容放进注释。
    while (start < source.size()) {
        if (source.substr(start, 2) == "//") return logicalLineEnd(source, start);
        if (source.substr(start, 2) == "/*") {
            start = blockCommentEnd(source, start);
        } else if (source[start] == '\r' || source[start] == '\n') {
            if (source[start - 1] != '\\') return lineEndingEnd(source, start);
            start = lineEndingEnd(source, start);
        } else {
            ++start;
        }
    }
    return source.size();
}

} // 命名空间 glsl_source 结束

NAMESPACE_END
