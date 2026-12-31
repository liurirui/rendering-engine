#pragma once

#include <Base/Constants.h>
#include <cstdint>
#include <filesystem>
#include <string_view>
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
    // 按展开顺序保留指定 include 及其子文件内容，用于核对程序间共享的数据和布局约定。
    std::map<std::filesystem::path, std::vector<std::string>> capturedIncludes;
    bool loaded = false;
    bool usesIncludes = false;
};

// 运行时和离线核对共用同一行尾规则。输入为注入变体宏前的展开源码。
std::uint64_t sourceHash(std::string_view source);
ExpandedSource expandIncludes(const std::filesystem::path& entry, const std::vector<std::filesystem::path>& captureIncludes = {});
bool dependenciesChanged(const FileTimes& previous, FileTimes& current);

} // 命名空间 shader_source 结束

NAMESPACE_END
