#pragma once

#include <Base/Constants.h>
#include <memory>
#include <cstdint>
#include <string>
#include <vector>

NAMESPACE_START

// 紧排 RGBA，首行沿用源图方向。颜色空间由材质槽决定，解码不转换伽马。
template<class T>
struct ImagePixels {
    std::unique_ptr<T, void(*)(void*)> pixels{nullptr, nullptr};
    int width = 0;
    int height = 0;
    std::string error;
    bool allocationFailed = false;
};

using EncodedImage = std::vector<unsigned char>;
bool fitsImageDecoder(std::uintmax_t size);
EncodedImage readImageBytes(const std::string& path);
ImagePixels<unsigned char> decodeImage(const unsigned char* bytes, int size);
ImagePixels<float> decodeHdrImage(const unsigned char* bytes, int size);

NAMESPACE_END
