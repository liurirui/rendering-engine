#pragma once

#include <Base/Constants.h>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

NAMESPACE_START

namespace shader_source {

using FileTimes = std::map<std::filesystem::path, std::optional<std::filesystem::file_time_type>>;

struct ExpandedSource {
    // 编译器的数字源编号可以用此列表查回文件。
    std::string text;
    std::vector<std::filesystem::path> files;
    FileTimes dependencies;
    bool loaded = false;
    bool usesIncludes = false;
};

ExpandedSource expandIncludes(const std::filesystem::path& entry);
bool dependenciesChanged(const FileTimes& previous, FileTimes& current);

} // 命名空间 shader_source 结束

NAMESPACE_END
