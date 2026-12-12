#pragma once

#include <Base/Constants.h>
#include <vulkan/vulkan.h>
#include <thread>

NAMESPACE_START

// 上传回收时，内存错误或超时不能证明提交已结束，改查同一围栏。
// 设备丢失后允许销毁设备子对象，不能再把资源作为可用结果交付。
template<class Wait, class Query>
VkResult waitForUploadRetirement(Wait wait, Query query) noexcept {
    auto status = wait();
    while (status != VK_SUCCESS && status != VK_ERROR_DEVICE_LOST) {
        std::this_thread::yield();
        status = query();
    }
    return status;
}

NAMESPACE_END
