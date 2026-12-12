#include "ImageDecode.h"
#include <StbImageDecode.h>
#include <stb_image.h>
#include <fstream>
#include <limits>
#include <mutex>

NAMESPACE_START

bool fitsImageDecoder(std::uintmax_t size) {
    return size > 0 && size <= (std::numeric_limits<int>::max)();
}

EncodedImage readImageBytes(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const std::streamoff size = file.tellg();
    if (size <= 0 || !fitsImageDecoder(static_cast<std::uintmax_t>(size))) return {};
    EncodedImage bytes(static_cast<std::size_t>(size));
    if (!file.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size)) return {};
    return bytes;
}

namespace {
// 随库 stb 共享失败原因。普通图片与 HDR 共用此锁，只覆盖解码和错误复制。
std::mutex decoderMutex;

template<class T>
void takePixels(ImagePixels<T>& image, T* pixels) {
    image.pixels = {pixels, stbi_image_free};
    if (!pixels) {
        const auto* reason = stbi_failure_reason();
        image.error = reason ? reason : "";
    } else if (image.width <= 0 || image.height <= 0 ||
        static_cast<std::size_t>(image.width) > (std::numeric_limits<std::size_t>::max)() / (4 * sizeof(T)) / image.height) {
        image.error = "invalid decoded dimensions";
        image.pixels.reset();
    }
}
}

ImagePixels<unsigned char> decodeImage(const unsigned char* bytes, int size) {
    ImagePixels<unsigned char> result;
    if (!bytes || size <= 0) {
        result.error = "missing or invalid image bytes";
        return result;
    }
    std::lock_guard<std::mutex> lock(decoderMutex);
    takePixels(result, decodeStbRgba8(bytes, size, result.width, result.height, result.allocationFailed));
    return result;
}

ImagePixels<float> decodeHdrImage(const unsigned char* bytes, int size) {
    ImagePixels<float> result;
    if (!bytes || size <= 0) return result;
    std::lock_guard<std::mutex> lock(decoderMutex);
    const auto decoded = decodeStbRgbaFloat(bytes, size);
    result.width = decoded.width;
    result.height = decoded.height;
    result.allocationFailed = decoded.allocationFailed;
    takePixels(result, decoded.pixels);
    return result;
}

NAMESPACE_END
