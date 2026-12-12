#pragma once

#include <glm/vec2.hpp>
#include <glm/vec4.hpp>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace volume_test {

// 仅显式指定目录的测试运行写出证据。源是已提交帧读回的线性 RGB。
class FogEvidence {
public:
    explicit FogEvidence(std::string_view backend) {
#if defined(_MSC_VER)
        char* output = nullptr;
        std::size_t length = 0;
        if (_dupenv_s(&output, &length, "ENGINE_WP17_CAPTURE_DIR") != 0) return;
        const std::unique_ptr<char, decltype(&std::free)> ownedOutput(output, std::free);
#else
        const auto* output = std::getenv("ENGINE_WP17_CAPTURE_DIR");
#endif
        if (!output || !*output) return;
        root_ = std::filesystem::path(output) / backend;
    }

    explicit operator bool() const { return !root_.empty(); }

    void write(std::string_view series, unsigned index, glm::ivec2 extent,
        const std::vector<glm::vec4>& pixels, bool displayLinear = false) const {
        if (!*this) return;
        if (extent.x <= 0 || extent.y <= 0 || pixels.size() != static_cast<std::size_t>(extent.x) * extent.y)
            throw std::runtime_error("fog evidence readback size is invalid");
        const auto folder = root_ / series;
        std::filesystem::create_directories(folder);
        const std::string name = std::to_string(10000 + index).substr(1) + ".ppm";
        std::ofstream file(folder / name, std::ios::binary);
        file << "P6\n" << extent.x << ' ' << extent.y << "\n255\n";
        for (int y = extent.y - 1; y >= 0; --y) {
            for (int x = 0; x < extent.x; ++x) {
                const auto pixel = pixels[static_cast<std::size_t>(y) * extent.x + x];
                for (int channel = 0; channel < 3; ++channel) {
                    const float value = std::isfinite(pixel[channel]) ? std::max(0.f, pixel[channel]) : 0.f;
                    const float linear = displayLinear ? std::min(value, 1.f) : -std::expm1(-value);
                    const float srgb = linear <= .0031308f ? 12.92f * linear : 1.055f * std::pow(linear, 1.f / 2.4f) - .055f;
                    file.put(static_cast<char>(std::lround(255.f * srgb)));
                }
            }
        }
        if (!file) throw std::runtime_error("fog evidence file could not be saved");
    }

private:
    std::filesystem::path root_;
};

} // 命名空间 volume_test 结束
