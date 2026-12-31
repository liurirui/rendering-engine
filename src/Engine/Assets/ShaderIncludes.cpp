#include "ShaderIncludes.h"

#include <RHI/ShaderSource.h>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <string_view>
#include <utility>

NAMESPACE_START

namespace shader_source {

std::uint64_t sourceHash(std::string_view source) {
    // FNV-1a 以 LF 为行尾，兼容 Git 在 Windows 检出时转换为 CRLF。
    std::uint64_t hash = 14695981039346656037ull;
    for (std::size_t index = 0; index < source.size(); ++index) {
        if (source[index] == '\r' && index + 1 < source.size() && source[index + 1] == '\n') continue;
        hash = (hash ^ static_cast<unsigned char>(source[index])) * 1099511628211ull;
    }
    return hash;
}

namespace {

const auto& fileTime(const std::filesystem::path& path, FileTimes& snapshot) {
    auto [entry, inserted] = snapshot.try_emplace(path);
    if (inserted) {
        std::error_code error;
        const auto time = std::filesystem::last_write_time(path, error);
        if (!error) entry->second = time;
    }
    return entry->second;
}

bool isLineBreak(char character) {
    return character == '\n' || character == '\r';
}

std::size_t skipContinuations(std::string_view source, std::size_t offset) {
    while (offset + 1 < source.size() && source[offset] == '\\' && isLineBreak(source[offset + 1]))
        offset = glsl_source::lineEndingEnd(source, offset + 1);
    return offset;
}

void blankComment(std::string& source, std::size_t begin, std::size_t end) {
    for (auto i = begin; i < end;) {
        const auto next = skipContinuations(source, i);
        if (next != i) {
            i = next;
        } else {
            if (!isLineBreak(source[i])) source[i] = ' ';
            ++i;
        }
    }
}

// 只修改用于定位指令的副本。块注释整体相当于一段空白，内部换行不会结束预处理指令。
std::optional<std::size_t> maskComments(std::string& source) {
    bool quoted = false;
    for (std::size_t i = 0; i < source.size();) {
        i = skipContinuations(source, i);
        if (i == source.size()) break;
        const auto second = skipContinuations(source, i + 1);
        const auto comment = !quoted && source[i] == '/' && second < source.size() ? source[second] : '\0';
        if (comment == '/') {
            const auto end = glsl_source::logicalLineEnd(source, i);
            blankComment(source, i, end);
            i = end;
        } else if (comment == '*') {
            auto end = second + 1;
            for (;;) {
                const auto star = source.find('*', end);
                if (star == std::string::npos) return i;
                const auto slash = skipContinuations(source, star + 1);
                if (slash < source.size() && source[slash] == '/') {
                    end = slash + 1;
                    break;
                }
                end = slash;
            }
            std::fill(source.begin() + i, source.begin() + end, ' ');
            i = end;
        } else {
            if (source[i] == '"') quoted = !quoted;
            if (isLineBreak(source[i])) quoted = false;
            ++i;
        }
    }
    return {};
}

std::string logicalLine(std::string_view source) {
    std::string line;
    for (std::size_t i = 0; i < source.size();) {
        i = skipContinuations(source, i);
        if (i < source.size()) line += source[i++];
    }
    return line;
}

std::string_view trim(std::string_view value) {
    constexpr auto whitespace = " \t\v\f\r\n";
    const auto first = value.find_first_not_of(whitespace);
    if (first == std::string_view::npos) return {};
    return value.substr(first, value.find_last_not_of(whitespace) - first + 1);
}

struct Directive {
    std::string_view name;
    std::string_view argument;
};

Directive readDirective(std::string_view line) {
    line = trim(line);
    if (line.empty() || line.front() != '#') return {};
    line = trim(line.substr(1));
    const auto name = line.substr(0, line.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789"));
    return {name, trim(line.substr(name.size()))};
}

// 空路径表示 include 指令格式有误。
std::string includePath(std::string_view line) {
    if (line.size() < 3 || line.front() != '"') return {};
    const auto closing = line.find('"', 1);
    if (closing == std::string_view::npos || closing == 1 || !trim(line.substr(closing + 1)).empty())
        return {};
    return std::string(line.substr(1, closing - 1));
}

struct Condition {
    std::size_t line;
    bool sawElse = false;
};

const char* checkConditional(std::string_view name, std::size_t line, std::vector<Condition>& conditions) {
    if (name == "if" || name == "ifdef" || name == "ifndef") {
        conditions.push_back({line});
        return nullptr;
    }
    if (name != "elif" && name != "else" && name != "endif") return nullptr;
    if (conditions.empty()) return "Shader include has a conditional directive without a matching opening directive";
    if (name == "endif") {
        conditions.pop_back();
    } else {
        if (conditions.back().sawElse) return "Shader include has a conditional branch after else";
        conditions.back().sawElse = name == "else";
    }
    return nullptr;
}

struct IncludeDirective {
    std::size_t start;
    std::size_t end;
    std::size_t line;
    std::size_t nextLine;
    std::string path;
};

struct SourceIssue {
    const char* message;
    std::size_t line;
};

struct File {
    std::filesystem::path identity;
    std::string source;
    std::vector<IncludeDirective> includes;
    std::size_t number = 0;
    bool loaded = false;
    std::optional<SourceIssue> issue;
};

class IncludeExpansion {
public:
    explicit IncludeExpansion(const std::vector<std::filesystem::path>& captureIncludes) {
        for (const auto& path : captureIncludes) result_.capturedIncludes.try_emplace(path.lexically_normal());
    }

    ExpandedSource run(const std::filesystem::path& entry) {
        const auto path = entry.lexically_normal();
        const auto& root = load(path);
        result_.loaded = root.loaded;
        if (root.loaded) append(path, root);
        return std::move(result_);
    }

private:
    const File& load(const std::filesystem::path& path) {
        auto [entry, inserted] = files_.try_emplace(path);
        auto& file = entry->second;
        if (!inserted) return file;
        file.number = result_.files.size();
        result_.files.push_back(path);
        if (!fileTime(path, result_.dependencies)) return file;
        std::error_code error;
        if (!std::filesystem::is_regular_file(path, error)) return file;
        file.identity = std::filesystem::canonical(path, error);
        if (error) file.identity = path;
        std::ifstream input(path, std::ios::binary);
        if (!input) return file;
        std::ostringstream contents;
        contents << input.rdbuf();
        if (input.bad()) return file;
        file.source = contents.str();
        file.loaded = true;

        auto masked = file.source;
        if (const auto unclosedComment = maskComments(masked)) {
            file.issue = SourceIssue{"Shader include has an unterminated block comment",
                1 + glsl_source::countLineBreaks(std::string_view(file.source).substr(0, *unclosedComment))};
            return file;
        }
        std::vector<Condition> conditions;
        std::size_t line = 1;
        for (std::size_t start = 0; start < masked.size();) {
            const auto end = glsl_source::logicalLineEnd(masked, start);
            const auto range = std::string_view(masked).substr(start, end - start);
            const auto nextLine = line + glsl_source::countLineBreaks(std::string_view(file.source).substr(start, end - start));
            const auto joined = range.find('\\') == std::string_view::npos ? std::string{} : logicalLine(range);
            const auto directive = readDirective(joined.empty() ? range : std::string_view(joined));
            if (directive.name == "include")
                file.includes.push_back({start, end, line, nextLine, includePath(directive.argument)});
            if (const auto* issue = checkConditional(directive.name, line, conditions)) {
                file.issue = SourceIssue{issue, line};
                break;
            }
            line = nextLine;
            start = end;
        }
        if (!file.issue && !conditions.empty())
            file.issue = SourceIssue{"Shader include has an unclosed conditional", conditions.back().line};
        result_.usesIncludes = result_.usesIncludes || !file.includes.empty();
        return file;
    }

    void append(const std::filesystem::path& path, const File& file) {
        const auto capture = result_.capturedIncludes.find(path);
        if (capture != result_.capturedIncludes.end()) capturedSubtrees_.push_back(&capture->second);
        for (auto* contents : capturedSubtrees_) contents->push_back(file.source);
        // 只检查当前路径栈。相同文件仍可经另一条边展开，由 GLSL 的宏或 include guard 决定其内容是否生效。
        stack_.push_back(&file);
        std::size_t cursor = 0;
        for (const auto& include : file.includes) {
            result_.text.append(file.source, cursor, include.start - cursor);
            appendInclude(path, file.number, include);
            // 子文件的末行可能没有行尾或以反斜杠结尾，空行将返回指令与其隔开。
            result_.text += "\n\n#line " + std::to_string(include.nextLine) + " " + std::to_string(file.number) + "\n";
            cursor = include.end;
        }
        result_.text.append(file.source, cursor, std::string::npos);
        stack_.pop_back();
        if (capture != result_.capturedIncludes.end()) capturedSubtrees_.pop_back();
    }

    void appendInclude(const std::filesystem::path& path, std::size_t parent, const IncludeDirective& include) {
        if (include.path.empty()) {
            reportError("Expected a quoted shader include path", parent, include.line, nullptr);
            return;
        }
        auto relative = include.path;
        std::replace(relative.begin(), relative.end(), '\\', '/');
        const auto child = (path.parent_path() / relative).lexically_normal();
        const auto& file = load(child);
        const auto repeats = std::any_of(stack_.begin(), stack_.end(),
            [&](const auto* ancestor) { return file.identity == ancestor->identity; });
        if (file.loaded && repeats) {
            reportError("Shader include cycle", parent, include.line, &file);
        } else if (!file.loaded) {
            reportError("Shader include could not be read", parent, include.line, &file);
        } else if (file.issue) {
            reportError(file.issue->message, file.number, file.issue->line, &file);
        } else {
            result_.text += "#line 1 " + std::to_string(file.number) + "\n";
            append(child, file);
        }
    }

    void reportError(const char* message, std::size_t parent, std::size_t line, const File* child) {
        // 依赖链用源编号表示，避免把路径内容解释为 GLSL。由编译器只报当前条件分支中的错误。
        result_.text += "#line " + std::to_string(line) + " " + std::to_string(parent) +
            "\n#error " + message + ". Include chain:";
        for (const auto* file : stack_) result_.text += " " + std::to_string(file->number) + " ->";
        if (child) result_.text += " " + std::to_string(child->number);
        else result_.text += " invalid directive";
        result_.text += '\n';
    }

    std::map<std::filesystem::path, File> files_;
    std::vector<const File*> stack_;
    std::vector<std::vector<std::string>*> capturedSubtrees_;
    ExpandedSource result_;
};

} // 匿名命名空间结束

ExpandedSource expandIncludes(const std::filesystem::path& entry, const std::vector<std::filesystem::path>& captureIncludes) {
    return IncludeExpansion(captureIncludes).run(entry);
}

bool dependenciesChanged(const FileTimes& previous, FileTimes& current) {
    return std::any_of(previous.begin(), previous.end(), [&](const auto& file) {
        return file.second != fileTime(file.first, current);
    });
}

} // 命名空间 shader_source 结束

NAMESPACE_END
