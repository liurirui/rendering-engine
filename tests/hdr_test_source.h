#pragma once

#include "shader_include_fixture.h"
#include <array>
#include <cmath>

namespace shader_test {

template<class ColorAt>
void writeRadianceHdr(IncludeSources& files, const char* path, int width, int height, ColorAt colorAt) {
    require(width >= 8 && width <= 127 && height > 0, "HDR fixture dimensions exceed the scanline writer");
    std::string source = "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y " + std::to_string(height) + " +X " + std::to_string(width) + "\n";
    std::vector<std::array<char, 4>> rgbe(width);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const auto color = colorAt(x, y);
            const float peak = (std::max)({color.r, color.g, color.b});
            rgbe[x] = {};
            if (peak <= 0.f) continue;
            // RGBE 每个像素共享指数。测试颜色选用可精确编码的二进制分数。
            int exponent = 0;
            std::frexp(peak, &exponent);
            const float scale = std::ldexp(256.f, -exponent);
            for (int channel = 0; channel < 3; ++channel)
                rgbe[x][channel] = static_cast<char>(static_cast<unsigned char>(color[channel] * scale));
            rgbe[x][3] = static_cast<char>(static_cast<unsigned char>(exponent + 128));
        }
        source.append({char(2), char(2), char(0), static_cast<char>(width)});
        for (int channel = 0; channel < 4; ++channel) {
            source.push_back(static_cast<char>(width));
            for (const auto& pixel : rgbe) source.push_back(pixel[channel]);
        }
    }
    files.write(path, source);
}

} // 命名空间 shader_test 结束
