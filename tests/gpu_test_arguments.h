#pragma once
#include <string_view>

namespace gpu_test {
// 在创建窗口或检查设备前验证参数，避免把输入错误报告成硬件不支持。
enum class Suite { Compute, Parity };

template <std::size_t N>
bool contains(const std::string_view (&names)[N], std::string_view value) {
    for (auto name : names)
        if (value == name) return true;
    return false;
}

inline bool validArguments(Suite suite, int argc, char** argv) {
    if (argc == 1) return true;
    if (argc < 2) return false;
    const std::string_view mode = argv[1];
    for (int i = 2; i < argc; ++i)
        if (!argv[i][0] || std::string_view(argv[i]).substr(0, 2) == "--") return false;

    if (suite == Suite::Parity) {
        if (mode == "--capture-viewer-gallery") return argc == 3 || argc == 4;
        if (mode == "--verify-fsr" || mode == "--verify-xess" || mode == "--verify-dlss")
            return argc == 2 || argc == 3;
        constexpr std::string_view withPath[]{
            "--capture-directional-shadows", "--capture-pbr-grid", "--capture-shutter", "--capture-taa",
            "--open-viewer-character", "--save-viewer-character", "--save-viewer-workbench-fixture",
            "--verify-display-effects", "--verify-viewer-project-switch"
        };
        if (contains(withPath, mode)) return argc == 3;
        constexpr std::string_view sections[]{
            "--parity-scene", "--parity-deformation", "--parity-projection", "--parity-temporal",
            "--parity-wire_native", "--parity-wire_upscale", "--parity-submission",
            "--measure-aa", "--measure-aa-stable", "--measure-bloom", "--measure-radial", "--measure-taa"
        };
        if (contains(sections, mode)) return argc == 2;
    }
    constexpr std::string_view prefix = "--verify-";
    if (argc != 2 || mode.substr(0, prefix.size()) != prefix) return false;
    const auto test = mode.substr(prefix.size());
    constexpr std::string_view common[]{
        "analytic-fog", "auto-exposure", "cluster-list", "compute-sampled", "directional-fog",
        "forward-plus", "froxel-fog", "froxel-history", "gtao", "hi-z", "ibl-cache", "local-light-fog",
        "luminance", "opaque-color", "optics", "scene-grade", "shader-includes", "shader-layout",
        "ssao", "ssr-trace", "storage-image", "storage-volume", "transmission", "transparent-fog",
        "volume-profiles", "weighted-transparency",
    };
    constexpr std::string_view compute[]{
        "auto-exposure-raster", "filmic", "forward-plus-raster", "froxel-fog-raster", "hi-z-raster",
        "luminance-raster", "scene-grade-atlas", "ssr-trace-raster", "upscaler-errors",
        "weighted-transparency-gl43", "weighted-transparency-half",
    };
    constexpr std::string_view parity[]{
        "aa-combinations", "character-tick", "compute-ssbo", "directional-cascades",
        "directional-shadow", "directional-shadow-quality", "display-color", "dynamic-resolution",
        "fxaa", "gpu-timing", "local-light-units", "local-shadow-cache", "pbr-grid", "pipeline-cache",
        "point-shadows", "render-scale", "shutter", "smaa", "spatial-aa", "spot-shadows", "taau",
        "upscaler-fallback", "wire",
    };
    return contains(common, test) || (suite == Suite::Compute ? contains(compute, test) : contains(parity, test));
}
}
