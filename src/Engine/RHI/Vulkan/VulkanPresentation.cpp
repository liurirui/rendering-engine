#include "VulkanInternal.h"

#include <Base/Logger.h>
#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>

NAMESPACE_START

void requireVulkan(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(std::string(operation) + " failed. VkResult=" + std::to_string(result));
    }
}

namespace {
VKAPI_ATTR VkBool32 VKAPI_CALL logValidation(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        ++*static_cast<std::atomic<unsigned int>*>(user);
        Logger::Error(data->pMessage);
    }
    else {
        Logger::Warn(data->pMessage);
    }
    return VK_FALSE;
}

bool supportsSwapchain(VkPhysicalDevice device) {
    std::uint32_t count = 0;
    requireVulkan(vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr), "Enumerate Vulkan extensions");
    std::vector<VkExtensionProperties> available(count);
    requireVulkan(vkEnumerateDeviceExtensionProperties(device, nullptr, &count, available.data()), "Read Vulkan extensions");
    return std::any_of(available.begin(), available.end(), [](const VkExtensionProperties& extension) {
        return std::strcmp(extension.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0;
    });
}

TextureFormat swapchainTextureFormat(VkFormat format) {
    switch (format) {
    case VK_FORMAT_B8G8R8A8_SRGB: return TextureFormat::BGRA8_SRGB;
    case VK_FORMAT_R8G8B8A8_SRGB: return TextureFormat::RGBA8_SRGB;
    case VK_FORMAT_B8G8R8A8_UNORM: return TextureFormat::BGRA8_UNorm;
    case VK_FORMAT_R8G8B8A8_UNORM: return TextureFormat::RGBA8_UNorm;
    default: throw std::runtime_error("Unsupported Vulkan swapchain format.");
    }
}

std::vector<VkPresentModeKHR> surfacePresentModes(VkPhysicalDevice device, VkSurfaceKHR surface) {
    std::uint32_t count = 0;
    requireVulkan(vkGetPhysicalDeviceSurfacePresentModesKHR(device, surface, &count, nullptr), "Count Vulkan present modes");
    std::vector<VkPresentModeKHR> modes(count);
    requireVulkan(vkGetPhysicalDeviceSurfacePresentModesKHR(device, surface, &count, modes.data()), "Read Vulkan present modes");
    modes.resize(count);
    return modes;
}

VkPresentModeKHR selectPresentMode(VkPhysicalDevice device, VkSurfaceKHR surface, bool vsync) {
    if (vsync) return VK_PRESENT_MODE_FIFO_KHR;
    const auto modes = surfacePresentModes(device, surface);
    const auto available = [&](VkPresentModeKHR mode) {
        return std::find(modes.begin(), modes.end(), mode) != modes.end();
    };
    if (available(VK_PRESENT_MODE_IMMEDIATE_KHR)) return VK_PRESENT_MODE_IMMEDIATE_KHR;
    if (available(VK_PRESENT_MODE_MAILBOX_KHR)) return VK_PRESENT_MODE_MAILBOX_KHR;
    return VK_PRESENT_MODE_FIFO_KHR;
}
} // 匿名命名空间结束

VulkanRenderContext::VulkanRenderContext() : state_(new State) {}
VulkanRenderContext::~VulkanRenderContext() = default;

void VulkanRenderContext::initialize(const std::vector<const char*>& instanceExtensions,
    const std::function<VkResult(VkInstance, VkSurfaceKHR*)>& createSurface, bool validation) {
    auto& s = *state_;
    if (s.instance) throw std::logic_error("Vulkan context already initialized.");
    auto extensions = instanceExtensions;
    s.loadXess(extensions);
    s.loadDlss(extensions);
    const char* layer = "VK_LAYER_KHRONOS_validation";
    VkDebugUtilsMessengerCreateInfoEXT debug{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    debug.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    debug.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    debug.pfnUserCallback = logValidation;
    debug.pUserData = &s.validationErrorCount;
    if (validation) extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.pApplicationName = "Render Engine";
    application.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo instance{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance.pApplicationInfo = &application;
    instance.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
    instance.ppEnabledExtensionNames = extensions.data();
    instance.enabledLayerCount = validation ? 1u : 0u;
    instance.ppEnabledLayerNames = validation ? &layer : nullptr;
    instance.pNext = validation ? &debug : nullptr;
    requireVulkan(vkCreateInstance(&instance, nullptr, &s.instance), "Create Vulkan instance");
    if (validation) {
        const auto createDebug = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(s.instance, "vkCreateDebugUtilsMessengerEXT"));
        if (!createDebug) throw std::runtime_error("Vulkan validation debug messenger is unavailable.");
        requireVulkan(createDebug(s.instance, &debug, nullptr, &s.messenger), "Create Vulkan debug messenger");
        Logger::Info(std::string("Vulkan validation callback active. layer=") + layer);
    }
    requireVulkan(createSurface(s.instance, &s.surface), "Create Vulkan window surface");
    s.loadFsr();

    std::uint32_t count = 0;
    requireVulkan(vkEnumeratePhysicalDevices(s.instance, &count, nullptr), "Enumerate Vulkan devices");
    std::vector<VkPhysicalDevice> devices(count);
    requireVulkan(vkEnumeratePhysicalDevices(s.instance, &count, devices.data()), "Read Vulkan devices");
    VkQueueFlags selectedQueueFlags = 0;
    for (auto physical : devices) {
        if (!supportsSwapchain(physical)) continue;
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(physical, &properties);
        if (properties.apiVersion < VK_API_VERSION_1_3) continue;
        VkPhysicalDeviceVulkan13Features features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceFeatures2 supported{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        supported.pNext = &features;
        vkGetPhysicalDeviceFeatures2(physical, &supported);
        if (!features.dynamicRendering || !features.synchronization2) continue;

        std::uint32_t queues = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &queues, nullptr);
        std::vector<VkQueueFamilyProperties> queueProperties(queues);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &queues, queueProperties.data());
        for (std::uint32_t index = 0; index < queues; ++index) {
            if (!(queueProperties[index].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
            VkBool32 canPresent = VK_FALSE;
            requireVulkan(vkGetPhysicalDeviceSurfaceSupportKHR(physical, index, s.surface, &canPresent), "Check Vulkan presentation support");
            if (!canPresent) continue;
            const auto flags = queueProperties[index].queueFlags;
            // 保留同一设备上的首个图形队列作为回退，优先用能同时执行计算的队列。
            if (s.physical && !(flags & VK_QUEUE_COMPUTE_BIT)) continue;
            s.physical = physical;
            s.queueFamily = index;
            selectedQueueFlags = flags;
            if (flags & VK_QUEUE_COMPUTE_BIT) break;
        }
        if (s.physical) {
            Logger::Info(std::string("Vulkan device selected. name=") + properties.deviceName +
                ", compute=" + ((selectedQueueFlags & VK_QUEUE_COMPUTE_BIT) ? "available" : "unavailable"));
            break;
        }
    }
    if (!s.physical) throw std::runtime_error("A Vulkan 1.3 graphics and presentation queue is required.");

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = s.queueFamily;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    const std::vector<const char*> baseExtensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkPhysicalDeviceVulkan13Features features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    features.dynamicRendering = VK_TRUE;
    features.synchronization2 = VK_TRUE;
    VkPhysicalDeviceFeatures available{};
    vkGetPhysicalDeviceFeatures(s.physical, &available);
    VkPhysicalDeviceFeatures2 enabled{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &features};
    enabled.features.independentBlend = available.independentBlend;
    VkPhysicalDeviceVulkan12Features vulkan12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    const bool computeQueue = (selectedQueueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
    s.enableFsrFeatures(enabled.features, vulkan12, features, computeQueue);

    auto createDevice = [&](const void* featureChain, const std::vector<const char*>& deviceExtensions) {
        VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        device.pNext = featureChain;
        device.queueCreateInfoCount = 1;
        device.pQueueCreateInfos = &queue;
        device.enabledExtensionCount = static_cast<std::uint32_t>(deviceExtensions.size());
        device.ppEnabledExtensionNames = deviceExtensions.data();
        return vkCreateDevice(s.physical, &device, nullptr, &s.device);
    };
    const auto baseFeatures = features;
    const auto baseVulkan12 = vulkan12;
    const auto baseEnabled = enabled;
    bool useDlss = true;
    bool useXess = true;
    const auto tryDevice = [&] {
        // 每次从基础功能重新开始，也丢弃 SDK 上次追加的设备特性。
        enabled = baseEnabled;
        vulkan12 = baseVulkan12;
        features = baseFeatures;
        auto deviceExtensions = baseExtensions;
        if (useDlss) {
            useDlss = s.enableDlssRequirements(deviceExtensions, vulkan12, computeQueue);
            if (useDlss) features.pNext = &vulkan12;
        }
        void* featureChain = &enabled;
        if (useXess) {
            // Intel 允许在原地修改链。查询失败时也要清掉可能已写入的功能。
            const auto beforeXessEnabled = enabled;
            const auto beforeXess13 = features;
            const auto beforeXess12 = vulkan12;
            useXess = s.enableXessRequirements(deviceExtensions, featureChain, computeQueue);
            if (!useXess) {
                enabled = beforeXessEnabled;
                features = beforeXess13;
                vulkan12 = beforeXess12;
                featureChain = &enabled;
            }
        }
        return createDevice(featureChain, deviceExtensions);
    };
    const auto requirementsRejected = [](VkResult result) {
        return result == VK_ERROR_FEATURE_NOT_PRESENT || result == VK_ERROR_EXTENSION_NOT_PRESENT;
    };
    auto createResult = tryDevice();
    const bool tryDlssAlone = useDlss && useXess;
    if (useDlss && requirementsRejected(createResult)) {
        useDlss = false;
        s.dlssAvailability = UpscalerAvailability::DeviceRequirementsUnavailable;
        createResult = tryDevice();
    }
    if (useXess && requirementsRejected(createResult)) {
        useXess = false;
        s.xessAvailability = UpscalerAvailability::DeviceRequirementsUnavailable;
        useDlss = tryDlssAlone;
        createResult = tryDevice();
        if (useDlss && requirementsRejected(createResult)) {
            s.dlssAvailability = UpscalerAvailability::DeviceRequirementsUnavailable;
            useDlss = false;
            createResult = tryDevice();
        }
    }
    requireVulkan(createResult, "Create Vulkan device");
    vkGetDeviceQueue(s.device, s.queueFamily, 0, &s.queue);
    s.initializeDlss();

    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = s.queueFamily;
    requireVulkan(vkCreateCommandPool(s.device, &pool, nullptr, &s.commands), "Create Vulkan command pool");
    VkCommandBufferAllocateInfo commands{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    commands.commandPool = s.commands;
    commands.commandBufferCount = 1;
    requireVulkan(vkAllocateCommandBuffers(s.device, &commands, &s.frame), "Allocate Vulkan frame command buffer");
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    requireVulkan(vkCreateFence(s.device, &fence, nullptr, &s.fence), "Create Vulkan frame fence");
    VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    requireVulkan(vkCreateSemaphore(s.device, &semaphore, nullptr, &s.acquired), "Create Vulkan acquire semaphore");

    std::vector<VkDescriptorPoolSize> descriptors{
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32768},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8192},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 8192}
    };
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(s.physical, &properties);
    if (selectedQueueFlags & VK_QUEUE_COMPUTE_BIT) {
        const auto& limits = properties.limits;
        ComputeWorkGroupLimits groups;
        std::copy_n(limits.maxComputeWorkGroupCount, groups.maxGroupCount.size(), groups.maxGroupCount.begin());
        std::copy_n(limits.maxComputeWorkGroupSize, groups.maxGroupSize.size(), groups.maxGroupSize.begin());
        groups.maxInvocationsPerGroup = limits.maxComputeWorkGroupInvocations;
        // 绑定编号按单集合预算设定上限，元素数量还受单阶段预算限制。
        const auto sampledBindings = (std::min)(limits.maxDescriptorSetSamplers, limits.maxDescriptorSetSampledImages);
        const auto sampledSlots = (std::min)({sampledBindings, limits.maxPerStageDescriptorSamplers,
            limits.maxPerStageDescriptorSampledImages});
        s.compute = ComputeCapabilities{groups, limits.maxDescriptorSetStorageBuffers,
            (std::min)({limits.maxDescriptorSetStorageBuffers, limits.maxPerStageDescriptorStorageBuffers, limits.maxPerStageResources}),
            limits.maxStorageBufferRange, limits.minStorageBufferOffsetAlignment, limits.maxDescriptorSetStorageImages,
            (std::min)(limits.maxDescriptorSetStorageImages, limits.maxPerStageDescriptorStorageImages), limits.maxPerStageResources,
            sampledBindings, sampledSlots};
        descriptors.push_back({VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8192});
        descriptors.push_back({VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 8192});
    }
    VkDescriptorPoolCreateInfo descriptorPool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    descriptorPool.maxSets = 4096;
    descriptorPool.poolSizeCount = static_cast<std::uint32_t>(descriptors.size());
    descriptorPool.pPoolSizes = descriptors.data();
    requireVulkan(vkCreateDescriptorPool(s.device, &descriptorPool, nullptr, &s.descriptors), "Create Vulkan frame descriptor pool");
    s.uniformAlignment = properties.limits.minUniformBufferOffsetAlignment;
    s.uniformRange = properties.limits.maxUniformBufferRange;
    s.vertexLocationLimit = properties.limits.maxVertexInputAttributes;
    s.vertexStrideLimit = properties.limits.maxVertexInputBindingStride;
    s.vertexOffsetLimit = properties.limits.maxVertexInputAttributeOffset;
    s.dynamicUniformBindingLimit = properties.limits.maxDescriptorSetUniformBuffersDynamic;
    s.stageResourceLimit = properties.limits.maxPerStageResources;
    s.uniforms = s.createBuffer(State::uniformCapacity, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, nullptr);
    const float defaultAttribute[] = {0.f, 0.f, 0.f, 1.f};
    s.defaultVertexAttribute = s.createBuffer(sizeof(defaultAttribute), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, defaultAttribute);
    void* uniformData = nullptr;
    requireVulkan(vkMapMemory(s.device, s.uniforms.memory, 0, State::uniformCapacity, 0, &uniformData), "Map Vulkan uniform memory");
    s.mappedUniforms = static_cast<unsigned char*>(uniformData);
    const std::uint32_t white = 0xffffffffu;
    TextureDesc fallback;
    fallback.debugName = "vulkan/white";
    fallback.width = fallback.height = 1;
    TextureUpload2D upload;
    upload.pixels = &white;
    upload.sizeBytes = sizeof(white);
    s.fallback = createTexture(fallback, &upload);
    if (!s.fallback) throw std::runtime_error("Vulkan fallback texture allocation failed.");
    fallback.debugName = "vulkan/white-cube";
    fallback.kind = TextureKind::Cube;
    fallback.usage = TextureUsage::Sampled | TextureUsage::ColorAttachment;
    s.cubeFallback = createTexture(fallback);
    if (!s.cubeFallback) throw std::runtime_error("Vulkan fallback cube allocation failed.");
    auto& cube = static_cast<State::Texture&>(*s.cubeFallback);
    s.submitUpload([&](VkCommandBuffer command) {
        VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.clearValue.color.float32[0] = attachment.clearValue.color.float32[1] =
            attachment.clearValue.color.float32[2] = attachment.clearValue.color.float32[3] = 1.0f;
        for (std::uint32_t face = 0; face < 6; ++face) {
            VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            barrier.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            barrier.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = cube.image;
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, face, 1};
            VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dependency.imageMemoryBarrierCount = 1;
            dependency.pImageMemoryBarriers = &barrier;
            vkCmdPipelineBarrier2(command, &dependency);
            attachment.imageView = cube.view(0, face);
            VkRenderingInfo clear{VK_STRUCTURE_TYPE_RENDERING_INFO};
            clear.renderArea.extent = {1, 1};
            clear.layerCount = 1;
            clear.colorAttachmentCount = 1;
            clear.pColorAttachments = &attachment;
            vkCmdBeginRendering(command, &clear);
            vkCmdEndRendering(command);
            barrier.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            barrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
            barrier.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
            barrier.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            vkCmdPipelineBarrier2(command, &dependency);
            cube.layouts[face] = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }
    });
}

void VulkanRenderContext::State::destroySwapchain() {
    images.clear();
    for (auto semaphore : rendered) if (semaphore) vkDestroySemaphore(device, semaphore, nullptr);
    rendered.clear();
    if (swapchain) vkDestroySwapchainKHR(device, swapchain, nullptr);
    swapchain = VK_NULL_HANDLE;
}

VulkanRenderContext::State::~State() {
    if (device) {
        vkDeviceWaitIdle(device);
        recording = submitted = false;
        collect();
        shutdownDlss();
        fallback.reset();
        cubeFallback.reset();
        destroySwapchain();
        if (timingQueries) vkDestroyQueryPool(device, timingQueries, nullptr);
        if (descriptors) vkDestroyDescriptorPool(device, descriptors, nullptr);
        if (mappedUniforms) vkUnmapMemory(device, uniforms.memory);
        destroyBuffer(uniforms);
        destroyBuffer(defaultVertexAttribute);
        destroyBuffer(windowReadback);
        if (acquired) vkDestroySemaphore(device, acquired, nullptr);
        if (fence) vkDestroyFence(device, fence, nullptr);
        if (commands) vkDestroyCommandPool(device, commands, nullptr);
        vkDestroyDevice(device, nullptr);
    }
    if (surface) vkDestroySurfaceKHR(instance, surface, nullptr);
    if (messenger) {
        const auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
        if (destroy) destroy(instance, messenger, nullptr);
    }
    if (instance) vkDestroyInstance(instance, nullptr);
}

void VulkanRenderContext::State::createSwapchain(int width, int height) {
    VkSurfaceCapabilitiesKHR capabilities{};
    requireVulkan(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &capabilities), "Query Vulkan surface capabilities");
    if (capabilities.currentExtent.width != (std::numeric_limits<std::uint32_t>::max)()) {
        extent = capabilities.currentExtent;
    }
    else {
        extent.width = (std::max)(capabilities.minImageExtent.width,
            (std::min)(capabilities.maxImageExtent.width, static_cast<std::uint32_t>(width)));
        extent.height = (std::max)(capabilities.minImageExtent.height,
            (std::min)(capabilities.maxImageExtent.height, static_cast<std::uint32_t>(height)));
    }
    if (!extent.width || !extent.height) {
        resizePending = true;
        return;
    }

    std::uint32_t count = 0;
    requireVulkan(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, nullptr), "Count Vulkan surface formats");
    if (!count) throw std::runtime_error("Vulkan window has no surface formats.");
    std::vector<VkSurfaceFormatKHR> formats(count);
    requireVulkan(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, formats.data()), "Read Vulkan surface formats");
    const auto preferred = preferSrgbWindow
        ? std::array{VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM}
        : std::array{VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB};
    VkSurfaceFormatKHR format = {VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    for (auto candidate : preferred) {
        const auto supported = std::find_if(formats.begin(), formats.end(), [&](const VkSurfaceFormatKHR& option) {
            return option.format == candidate && option.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        });
        if (supported != formats.end()) {
            format = *supported;
            break;
        }
    }
    if (formats.size() == 1 && formats[0].format == VK_FORMAT_UNDEFINED) format.format = preferred[0];
    const auto engineFormat = swapchainTextureFormat(format.format);
    VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    info.surface = surface;
    info.minImageCount = requestedWindowImages
        ? (std::max)(requestedWindowImages, capabilities.minImageCount) : capabilities.minImageCount + 1;
    if (capabilities.maxImageCount) info.minImageCount = (std::min)(info.minImageCount, capabilities.maxImageCount);
    info.imageFormat = format.format;
    info.imageColorSpace = format.colorSpace;
    info.imageExtent = extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    windowReadbackSupported = windowReadbackEnabled && (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    if (windowReadbackSupported) info.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    info.preTransform = capabilities.currentTransform;
    const auto alphaFlags = capabilities.supportedCompositeAlpha;
    info.compositeAlpha = static_cast<VkCompositeAlphaFlagBitsKHR>(alphaFlags & (~alphaFlags + 1u));
    info.presentMode = selectPresentMode(physical, surface, vsync);
    info.clipped = VK_TRUE;
    destroySwapchain();
    requireVulkan(vkCreateSwapchainKHR(device, &info, nullptr, &swapchain), "Create Vulkan swapchain");
    requireVulkan(vkGetSwapchainImagesKHR(device, swapchain, &count, nullptr), "Count Vulkan swapchain images");
    std::vector<VkImage> nativeImages(count);
    requireVulkan(vkGetSwapchainImagesKHR(device, swapchain, &count, nativeImages.data()), "Read Vulkan swapchain images");
    nativeImages.resize(count);
    TextureDesc desc;
    desc.debugName = "swapchain";
    desc.width = extent.width;
    desc.height = extent.height;
    desc.format = engineFormat;
    desc.usage = TextureUsage::ColorAttachment;
    VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    rendered.resize(count, VK_NULL_HANDLE);
    for (std::size_t index = 0; index < nativeImages.size(); ++index) {
        std::unique_ptr<Texture> texture(new Texture(*this, desc));
        texture->format = format.format;
        texture->image = nativeImages[index];
        texture->layouts.push_back(VK_IMAGE_LAYOUT_UNDEFINED);
        images.push_back(std::move(texture));
        requireVulkan(vkCreateSemaphore(device, &semaphore, nullptr, &rendered[index]), "Create Vulkan image present semaphore");
    }
    requestedWidth = width;
    requestedHeight = height;
    swapchainFormat = format.format;
    swapchainMinimumImages = info.minImageCount;
    surfaceMaximumImages = capabilities.maxImageCount;
    presentMode = info.presentMode;
    resizePending = false;
    Logger::Info("Vulkan swapchain ready. width=" + std::to_string(extent.width) + ", height=" + std::to_string(extent.height) +
        ", requested VSync=" + std::to_string(vsync) + ", present mode=" + std::to_string(presentMode));
}

bool VulkanRenderContext::beginFrame(int width, int height) {
    auto& s = *state_;
    if (s.recording) throw std::logic_error("Vulkan frame already active.");
    if (width <= 0 || height <= 0) return false;
    auto submission = std::make_shared<FrameSubmission>();
    requireVulkan(vkWaitForFences(s.device, 1, &s.fence, VK_TRUE, UINT64_MAX), "Wait for Vulkan frame");
    s.submitted = false;
    s.collect();
    const auto validationBaseline = validationErrors();
    if (s.resizePending || width != s.requestedWidth || height != s.requestedHeight) {
        waitIdle();
        s.createSwapchain(width, height);
        if (s.resizePending) return false;
    }
    const auto result = vkAcquireNextImageKHR(s.device, s.swapchain, UINT64_MAX, s.acquired, VK_NULL_HANDLE, &s.imageIndex);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        s.resizePending = true;
        return false;
    }
    if (result == VK_SUBOPTIMAL_KHR) s.resizePending = true;
    else requireVulkan(result, "Acquire Vulkan swapchain image");
    requireVulkan(vkResetCommandBuffer(s.frame, 0), "Reset Vulkan frame commands");
    requireVulkan(vkResetDescriptorPool(s.device, s.descriptors, 0), "Reset Vulkan frame descriptors");
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    requireVulkan(vkBeginCommandBuffer(s.frame, &info), "Begin Vulkan frame commands");
    s.sampled.fill(nullptr);
    s.sampledVolumes.fill(nullptr);
    s.uniformAllocator.reset();
    s.frameValidationErrorBaseline = validationBaseline;
    s.frameSubmission = std::move(submission);
    s.recording = true;
    s.timingActive = false;
    s.timingFinished = false;
    return true;
}

std::shared_ptr<const FrameSubmission> VulkanRenderContext::recordingSubmission() const {
    return state_->recording ? state_->frameSubmission : nullptr;
}

Texture2D& VulkanRenderContext::backbuffer() {
    if (!state_->recording) throw std::logic_error("Vulkan backbuffer requested outside a frame.");
    return *state_->images[state_->imageIndex];
}

VulkanWindowDevice VulkanRenderContext::windowDevice() const {
    const auto& s = *state_;
    return {s.instance, s.physical, s.device, s.queue, s.queueFamily};
}

VulkanWindowAttachment VulkanRenderContext::windowAttachment() const {
    const auto& s = *state_;
    return {s.swapchainFormat, s.swapchainMinimumImages, static_cast<std::uint32_t>(s.images.size()),
        s.windowReadbackSupported, s.surfaceMaximumImages};
}

void VulkanRenderContext::setVSync(bool enabled) {
    if (state_->vsync == enabled) return;
    // 已获取的图像照常完成，本请求在下一次获取前重建交换链。
    state_->vsync = enabled;
    state_->resizePending = true;
}

void VulkanRenderContext::requestWindowImageCount(std::uint32_t minimum) {
    if (state_->requestedWindowImages == minimum) return;
    state_->requestedWindowImages = minimum;
    state_->resizePending = true;
}

VkPresentModeKHR VulkanRenderContext::windowPresentMode() const {
    return state_->presentMode;
}

std::vector<VkPresentModeKHR> VulkanRenderContext::windowPresentModes() const {
    return surfacePresentModes(state_->physical, state_->surface);
}

void VulkanRenderContext::enableWindowReadback(VulkanWindowColorPreference color) {
    state_->windowReadbackEnabled = true;
    state_->preferSrgbWindow = color == VulkanWindowColorPreference::Srgb;
    state_->resizePending = true;
}

VkCommandBuffer VulkanRenderContext::windowDrawCommands() const {
    const auto& s = *state_;
    if (!s.recording || !s.rendering || !s.presenting)
        throw std::logic_error("Vulkan window commands require the active swapchain rendering scope.");
    return s.frame;
}

bool VulkanRenderContext::present() {
    auto& s = *state_;
    if (!s.recording || s.rendering) throw std::logic_error("Invalid Vulkan frame state for presentation.");
    if (!transitionTexture(backbuffer(), TextureAccess::Present, {})) {
        throw std::runtime_error("Vulkan backbuffer transition failed.");
    }
    requireVulkan(vkEndCommandBuffer(s.frame), "Finish Vulkan frame commands");
    VkSemaphoreSubmitInfo acquire{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    acquire.semaphore = s.acquired;
    acquire.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSemaphoreSubmitInfo release{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    release.semaphore = s.rendered[s.imageIndex];
    release.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    command.commandBuffer = s.frame;
    VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    submit.waitSemaphoreInfoCount = 1;
    submit.pWaitSemaphoreInfos = &acquire;
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos = &command;
    submit.signalSemaphoreInfoCount = 1;
    submit.pSignalSemaphoreInfos = &release;
    requireVulkan(vkResetFences(s.device, 1, &s.fence), "Reset Vulkan frame fence");
    requireVulkan(vkQueueSubmit2(s.queue, 1, &submit, s.fence), "Submit Vulkan frame");
    s.frameSubmission->submitted = true;
    s.recording = false;
    s.submitted = true;

    VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &release.semaphore;
    present.swapchainCount = 1;
    present.pSwapchains = &s.swapchain;
    present.pImageIndices = &s.imageIndex;
    const auto result = vkQueuePresentKHR(s.queue, &present);
    // 调用方可以在后续帧取图，呈现结果只属于实际记录复制的提交。
    if (s.windowReadbackSubmission == s.frameSubmission && s.windowReadback.buffer)
        s.windowReadbackPresented = result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR;
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) s.resizePending = true;
    else requireVulkan(result, "Present Vulkan frame");
    return result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR;
}

void VulkanRenderContext::waitIdle() {
    if (state_->recording) throw std::logic_error("Cannot wait for an unsubmitted Vulkan frame.");
    requireVulkan(vkDeviceWaitIdle(state_->device), "Wait for Vulkan device");
    state_->submitted = false;
    state_->collect();
}

unsigned int VulkanRenderContext::validationErrors() const { return state_->validationErrorCount.load(); }

VulkanGraphicsPipelineCacheStats VulkanRenderContext::graphicsPipelineCacheStats() const {
    return state_->graphicsPipelineStats;
}

VulkanGraphicsDescriptorCacheStats VulkanRenderContext::graphicsDescriptorCacheStats() const {
    return state_->graphicsDescriptorStats;
}

NAMESPACE_END
