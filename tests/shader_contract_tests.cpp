#include <Assets/ShaderIncludes.h>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string_view>

using namespace realtimerenderingengine;

namespace {
struct Contract {
    const char* name;
    const char* file;
    bool standalone = false;
};

constexpr Contract contracts[] = {
    {"litVertex", "default_lit.vert"},
    {"litFragment", "default_lit.frag"},
    {"depthVertex", "depth_only.vert"},
    {"deformedDepthVertex", "deformed_depth.vert"},
    {"depthFragment", "depth_only.frag"},
    {"clusterStorage", "lighting/cluster_data.glsl", true},
    {"fogStorage", "froxel_fog_storage.glsl", true}
};
}

int main(int argc, char** argv) {
    const bool generate = argc == 3 && std::string_view(argv[1]) == "--generate";
    if (!generate && argc != 1) {
        std::cerr << "usage: shader_contract_tests [--generate output-directory]\n";
        return 2;
    }
    std::ostringstream header;
    header << "#pragma once\n\n#include <Base/Constants.h>\n#include <cstdint>\n\n"
              "NAMESPACE_START\nnamespace builtin_shader {\n\n"
              "// 由 shader_contract_tests 生成，更新前须核对绑定布局和绘制快路径。\n";
    for (const auto& contract : contracts) {
        const auto file = std::filesystem::path("resources/shaders") / contract.file;
        const auto expanded = shader_source::expandIncludes(file);
        // 存储布局的运行时校验只接受单个无子依赖的声明。缺文件或循环也不能成为受信版本。
        if (!expanded.loaded || (contract.standalone && expanded.usesIncludes) ||
            expanded.text.find("#error ") != std::string::npos) {
            std::cerr << "Invalid shader dependency: " << file << '\n';
            return 1;
        }
        header << "inline constexpr std::uint64_t " << contract.name << " = 0x"
               << std::hex << shader_source::sourceHash(expanded.text) << "ull;\n";
    }
    header << "\n}\nNAMESPACE_END\n";
    constexpr auto filename = "BuiltinShaderFingerprints.h";
    if (generate) {
        // 只显式生成候选文件。正常构建、测试和热重载都不得自动接受改动。
        std::ofstream candidate(std::filesystem::path(argv[2]) / filename, std::ios::binary);
        candidate << header.str();
        candidate.close();
        return candidate ? 0 : 1;
    }
    std::ifstream checked(std::filesystem::path("src/Engine/Assets") / filename);
    std::ostringstream reference;
    reference << checked.rdbuf();
    if (!checked || reference.str() != header.str()) {
        std::cerr << "Shader contract mismatch. Review the changes and run shader_contract_tests --generate build.\n";
        return 1;
    }
    return 0;
}
