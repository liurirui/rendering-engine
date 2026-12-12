#include "StbImageDecode.h"

#include <cstdlib>
#include <utility>

namespace {
thread_local bool* watchedAllocationFailure = nullptr;
#ifdef ENGINE_STB_ALLOCATION_TESTING
thread_local bool rejectNextImageAllocation = false;
#endif

void* recordImageAllocation(void* result, std::size_t size) {
    if (!result && size && watchedAllocationFailure) *watchedAllocationFailure = true;
    return result;
}

void* allocateImageBytes(std::size_t size) {
#ifdef ENGINE_STB_ALLOCATION_TESTING
    if (std::exchange(rejectNextImageAllocation, false)) return recordImageAllocation(nullptr, size);
#endif
    return recordImageAllocation(std::malloc(size), size);
}

void* reallocateImageBytes(void* pointer, std::size_t size) {
    return recordImageAllocation(std::realloc(pointer, size), size);
}
}

#define STBI_MALLOC(size) allocateImageBytes(size)
#define STBI_REALLOC(pointer, size) reallocateImageBytes(pointer, size)
#define STBI_FREE(pointer) std::free(pointer)
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

namespace realtimerenderingengine {

unsigned char* decodeStbRgba8(const unsigned char* bytes, int size, int& width, int& height, bool& allocationFailed) {
    allocationFailed = false;
    auto* previous = std::exchange(watchedAllocationFailure, &allocationFailed);
    int channels = 0;
    auto* pixels = stbi_load_from_memory(bytes, size, &width, &height, &channels, STBI_rgb_alpha);
    watchedAllocationFailure = previous;
    return pixels;
}

StbDecodedRgba decodeStbRgbaFloat(const unsigned char* bytes, int size) {
    StbDecodedRgba result;
    auto* previous = std::exchange(watchedAllocationFailure, &result.allocationFailed);
    result.pixels = stbi_loadf_from_memory(bytes, size, &result.width, &result.height, nullptr, STBI_rgb_alpha);
    watchedAllocationFailure = previous;
    return result;
}

#ifdef ENGINE_STB_ALLOCATION_TESTING
namespace testing {
void failNextStbAllocation() { rejectNextImageAllocation = true; }
}
#endif

} // 命名空间 realtimerenderingengine 结束
