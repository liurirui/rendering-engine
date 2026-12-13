#pragma once

#include "GlfwImGuiContext.h"
#include <RHI/Vulkan/VulkanRenderContext.h>

namespace realtimerenderingengine {

// 平台连接随窗口存活，Vulkan 绘制状态随实际交换链格式及图像数更新。
class VulkanWorkbenchUi {
public:
    ~VulkanWorkbenchUi();
    bool initialize(GLFWwindow* window);
    void beginFrame(VulkanRenderContext& context, bool replaceFonts = false);
    bool render(VulkanRenderContext& context);
    void shutdown();

private:
    void prepareRenderer(VulkanWindowDevice device, VulkanWindowAttachment attachment);
    void destroyRenderer();

    GlfwImGuiContext window_;
    VkDevice device_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptors_ = VK_NULL_HANDLE;
    VulkanWindowAttachment attachment_{};
};

}
