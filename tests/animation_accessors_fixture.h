#pragma once

#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace animation_test {
inline std::array<std::filesystem::path, 2> writeRejectedAccessors(const std::filesystem::path& directory,
    const std::filesystem::path& fixture) {
    namespace fs = std::filesystem;
    std::ifstream input(fixture, std::ios::binary);
    const std::string source{std::istreambuf_iterator<char>(input), {}};
    // 夹具的时间 accessor 10 指向仅含两个 float 的 bufferView 10。
    const auto view = source.find("\"bufferView\": 10");
    const auto start = source.rfind('{', view);
    const auto end = source.find('}', view);
    const auto count = source.find("\"count\": 2", view);
    if (view == std::string::npos || start == std::string::npos || end == std::string::npos || count >= end)
        throw std::runtime_error("could not locate the glTF time accessor fixture");

    auto shortView = source;
    shortView.replace(count, std::string("\"count\": 2").size(), "\"count\": 3");
    auto oversizedSparse = source;
    // 仅一个稀疏覆盖项有效，声明的展开秒数组超过 64 MiB，测试无须创建大缓冲。
    oversizedSparse.replace(start, end - start + 1,
        R"({"componentType":5126,"type":"SCALAR","count":8388609,"sparse":{"count":1,"indices":{"bufferView":5,"componentType":5123},"values":{"bufferView":10}}})");

    fs::create_directories(directory);
    const std::array<fs::path, 2> paths{directory / "short_animation_view.gltf", directory / "sparse_animation_budget.gltf"};
    const std::array<const std::string*, 2> cases{&shortView, &oversizedSparse};
    for (std::size_t i = 0; i < paths.size(); ++i) {
        std::ofstream output(paths[i], std::ios::binary);
        output << *cases[i];
        output.close();
        if (!output) throw std::runtime_error("could not write the glTF rejection fixture");
    }
    return paths;
}
}
