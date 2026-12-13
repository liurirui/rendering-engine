#include "VulkanWorkbenchUi.h"

#include <Engine/Base/Logger.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_vulkan.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace realtimerenderingengine {
namespace {

void checkVulkan(VkResult result) {
    if (result != VK_SUCCESS)
        throw std::runtime_error("Vulkan workbench UI failed. VkResult=" + std::to_string(result));
}

PFN_vkVoidFunction loadUiVulkanFunction(const char* name, void* instance) {
    // 仓内 1.91.4 WIP 查找 KHR 别名。当前 RHI 启用 Vulkan 1.3 核心动态渲染。
    if (std::strcmp(name, "vkCmdBeginRenderingKHR") == 0) name = "vkCmdBeginRendering";
    if (std::strcmp(name, "vkCmdEndRenderingKHR") == 0) name = "vkCmdEndRendering";
    return vkGetInstanceProcAddr(static_cast<VkInstance>(instance), name);
}

void prepareUiVertexColors(ImDrawData& draw, VkFormat format) {
    if (format != VK_FORMAT_B8G8R8A8_SRGB && format != VK_FORMAT_R8G8B8A8_SRGB) return;
    // ImGui 的顶点 RGB 保存 sRGB 码值。在 sRGB 附件上先还原线性 RGB，由附件编码一次。
    const auto decode = [](float value) {
        return value <= .04045f ? value / 12.92f : std::pow((value + .055f) / 1.055f, 2.4f);
    };
    for (auto* list : draw.CmdLists) {
        for (auto& vertex : list->VtxBuffer) {
            auto color = ImGui::ColorConvertU32ToFloat4(vertex.col);
            color.x = decode(color.x);
            color.y = decode(color.y);
            color.z = decode(color.z);
            vertex.col = ImGui::ColorConvertFloat4ToU32(color);
        }
    }
}

}

VulkanWorkbenchUi::~VulkanWorkbenchUi() {
    shutdown();
}

bool VulkanWorkbenchUi::initialize(GLFWwindow* window) {
    return window_.initialize(window, ImGui_ImplGlfw_InitForVulkan);
}

void VulkanWorkbenchUi::prepareRenderer(VulkanWindowDevice device, VulkanWindowAttachment attachment) {
    if (descriptors_ && attachment_.format == attachment.format &&
        attachment_.minimumImages == attachment.minimumImages && attachment_.imageCount == attachment.imageCount) return;

    // 获取帧前已等上一帧围栏，交换链重建也等设备空闲。旧 UI 资源已退出在飞帧。
    destroyRenderer();
    const auto minimum = (std::max)(2u, attachment.minimumImages);
    if (attachment.imageCount < minimum) throw std::runtime_error("Too few Vulkan swapchain images for ImGui.");
    if (!ImGui_ImplVulkan_LoadFunctions(loadUiVulkanFunction, device.instance))
        throw std::runtime_error("Could not load Vulkan workbench functions.");

    device_ = device.device;
    // 字体和界面贴图使用跨帧描述符，不借用 RHI 每帧复位的池。
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pool.maxSets = size.descriptorCount;
    pool.poolSizeCount = 1;
    pool.pPoolSizes = &size;
    checkVulkan(vkCreateDescriptorPool(device_, &pool, nullptr, &descriptors_));

    attachment_ = attachment;
    ImGui_ImplVulkan_InitInfo info{};
    info.Instance = device.instance;
    info.PhysicalDevice = device.physicalDevice;
    info.Device = device_;
    info.QueueFamily = device.queueFamily;
    info.Queue = device.graphicsQueue;
    info.DescriptorPool = descriptors_;
    info.MinImageCount = minimum;
    info.ImageCount = attachment_.imageCount;
    info.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    info.CheckVkResultFn = checkVulkan;
    info.UseDynamicRendering = true;
    info.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    info.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    info.PipelineRenderingCreateInfo.pColorAttachmentFormats = &attachment_.format;
    if (!ImGui_ImplVulkan_Init(&info)) throw std::runtime_error("Could not initialize Vulkan workbench renderer.");
    Logger::Info("Vulkan workbench renderer ready. images=" + std::to_string(info.ImageCount) +
        ", min=" + std::to_string(minimum) + ", format=" + std::to_string(attachment_.format));
}

void VulkanWorkbenchUi::beginFrame(VulkanRenderContext& context, bool replaceFonts) {
    window_.makeCurrent();
    prepareRenderer(context.windowDevice(), context.windowAttachment());
    // 已成功获取当前帧并等过上一帧围栏。NewFrame 只在没有字体纹理时上传新图集。
    if (replaceFonts) ImGui_ImplVulkan_DestroyFontsTexture();
    ImGui_ImplVulkan_NewFrame();
    window_.beginFrame();
}

bool VulkanWorkbenchUi::render(VulkanRenderContext& context) {
    auto* draw = window_.finishFrame();
    if (!draw || draw->TotalIdxCount == 0) return false;
    prepareUiVertexColors(*draw, attachment_.format);
    ImGui_ImplVulkan_RenderDrawData(draw, context.windowDrawCommands());
    return true;
}

void VulkanWorkbenchUi::destroyRenderer() {
    if (!descriptors_) return;
    window_.makeCurrent();
    if (ImGui::GetIO().BackendRendererUserData) ImGui_ImplVulkan_Shutdown();
    vkDestroyDescriptorPool(device_, descriptors_, nullptr);
    descriptors_ = VK_NULL_HANDLE;
}

void VulkanWorkbenchUi::shutdown() {
    // 退出时可能还有一帧在途。设备丢失时也继续释放句柄。
    if (descriptors_) vkDeviceWaitIdle(device_);
    destroyRenderer();
    window_.shutdown();
}

}
