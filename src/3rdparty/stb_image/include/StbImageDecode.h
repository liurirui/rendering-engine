#pragma once

namespace realtimerenderingengine {

// 分配错误与格式错误分开上报，模型加载可在内存恢复后重试。成功时由调用方用 stbi_image_free 释放。
unsigned char* decodeStbRgba8(const unsigned char* bytes, int size, int& width, int& height, bool& allocationFailed);

struct StbDecodedRgba {
    // 成功时包含紧密排列的四通道浮点像素，由调用方通过 stbi_image_free 释放。
    float* pixels = nullptr;
    int width = 0;
    int height = 0;
    bool allocationFailed = false;
};

// stb_image 的格式分派可能覆盖内部错误文本。分配失败随这次浮点解码独立返回。
StbDecodedRgba decodeStbRgbaFloat(const unsigned char* bytes, int size);

} // 命名空间 realtimerenderingengine 结束
