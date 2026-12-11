#pragma once

namespace realtimerenderingengine {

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
