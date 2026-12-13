#include "VulkanInternal.h"
#include "VulkanUpload.h"
#include <cstdio>

#include <Base/Logger.h>
#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <glm/gtc/packing.hpp>

NAMESPACE_START

UpscalerAvailability VulkanRenderContext::externalUpscalerAvailability(ExternalUpscalerKind kind) const {
    switch (kind) {
    case ExternalUpscalerKind::Fsr: return state_->fsrAvailability;
    case ExternalUpscalerKind::Xess: return state_->xessAvailability;
    case ExternalUpscalerKind::Dlss: return state_->dlssAvailability;
    }
    return UpscalerAvailability::SdkUnavailable;
}

std::unique_ptr<ExternalUpscaler> VulkanRenderContext::createExternalUpscaler(ExternalUpscalerKind kind) {
    switch (kind) {
    case ExternalUpscalerKind::Fsr: return createFsrUpscaler();
    case ExternalUpscalerKind::Xess: return createXessUpscaler();
    case ExternalUpscalerKind::Dlss: return createDlssUpscaler();
    }
    return {};
}

namespace {
struct TimestampProperties {
    std::uint32_t bits = 0;
    double nanoseconds = 0.0;
};

TimestampProperties queryTimestampProperties(VkPhysicalDevice physical, std::uint32_t queueFamily) {
    std::uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    return {families[queueFamily].timestampValidBits, properties.limits.timestampPeriod};
}

double elapsedMilliseconds(std::uint64_t start, std::uint64_t end, TimestampProperties clock) {
    auto ticks = end - start;
    if (clock.bits < 64) ticks &= (std::uint64_t{1} << clock.bits) - 1;
    return ticks * clock.nanoseconds / 1.0e6;
}

std::uint32_t layers(const TextureDesc& desc) { return desc.kind == TextureKind::Cube ? 6u : 1u; }

std::size_t texelBytes(TextureFormat format) {
    switch (format) {
    case TextureFormat::R8_UNorm: return 1;
    case TextureFormat::RGBA32_Float: return 16;
    case TextureFormat::RGBA16_Float: return 8;
    default: return 4;
    }
}

bool supportsColorReadback(TextureFormat format) {
    return format == TextureFormat::R8_UNorm || format == TextureFormat::RG16_Float ||
        format == TextureFormat::RGBA16_Float || format == TextureFormat::RGBA32_Float ||
        format == TextureFormat::RGBA8_UNorm || format == TextureFormat::RGBA8_SRGB;
}

// RHI 支持的采样数，其数值与 Vulkan 对应标志位的值相同。
VkSampleCountFlagBits vulkanSamples(std::uint32_t samples) {
    return static_cast<VkSampleCountFlagBits>(samples);
}

VkImageUsageFlags imageUsage(const TextureDesc& desc, bool hasUpload) {
    VkImageUsageFlags usage = 0;
    if (hasUsage(desc.usage, TextureUsage::Sampled)) usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (hasUsage(desc.usage, TextureUsage::Storage)) usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (hasUsage(desc.usage, TextureUsage::ColorAttachment)) {
        usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (desc.samples == 1 && supportsColorReadback(desc.format)) usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    if (hasUsage(desc.usage, TextureUsage::DepthStencilAttachment)) usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    const bool mipmapped = textureMipCount(desc) > 1;
    if (mipmapped || hasUsage(desc.usage, TextureUsage::ResolveSource)) usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (hasUpload || mipmapped || hasUsage(desc.usage, TextureUsage::ResolveDestination) ||
        hasUsage(desc.usage, TextureUsage::TransferDestination)) usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    return usage;
}

VkImageAspectFlags imageAspects(TextureFormat format) {
    if (format == TextureFormat::D24_UNorm) return VK_IMAGE_ASPECT_DEPTH_BIT;
    if (format == TextureFormat::D24_UNorm_S8_UInt) return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    return VK_IMAGE_ASPECT_COLOR_BIT;
}

VkImageView createView(VkDevice device, VkImage image, VkFormat format, VkImageViewType kind,
    VkImageAspectFlags aspects, std::uint32_t mip, std::uint32_t mips, std::uint32_t layer, std::uint32_t layerCount) {
    VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    info.image = image;
    info.viewType = kind;
    info.format = format;
    info.subresourceRange = {aspects, mip, mips, layer, layerCount};
    VkImageView view = VK_NULL_HANDLE;
    requireVulkan(vkCreateImageView(device, &info, nullptr, &view), "Create Vulkan image view");
    return view;
}

struct ImageSync {
    VkPipelineStageFlags2 stage;
    VkAccessFlags2 access;
};

ImageSync syncFor(VkImageLayout layout) {
    switch (layout) {
    case VK_IMAGE_LAYOUT_GENERAL:
        return {VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        return {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT};
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        return {VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        // 同一个 ShaderSample 声明也用于同队列的外部计算采样。
        return {VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT};
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return {VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT};
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return {VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
    default: return {VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE};
    }
}

ImageSync storageImageSync(TextureAccess access) {
    VkPipelineStageFlags2 stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    VkAccessFlags2 mask = VK_ACCESS_2_NONE;
    if (access == TextureAccess::StorageRead || access == TextureAccess::StorageReadWrite || overwritesStorage(access))
        mask |= VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
    if (writesStorage(access)) mask |= VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    if (access == TextureAccess::StorageOverwriteWithClear) {
        stage |= VK_PIPELINE_STAGE_2_CLEAR_BIT;
        mask |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
    }
    return {stage, mask};
}

bool writeLayout(VkImageLayout layout) {
    return layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
        layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL || layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
}

void imageBarrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspects, VkImageLayout previous,
    VkImageLayout next, std::uint32_t mip, std::uint32_t layer, ImageSync source, ImageSync destination) {
    VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    barrier.srcStageMask = source.stage;
    barrier.srcAccessMask = source.access;
    barrier.dstStageMask = destination.stage;
    barrier.dstAccessMask = destination.access;
    barrier.oldLayout = previous;
    barrier.newLayout = next;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {aspects, mip, 1, layer, 1};
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(cmd, &dependency);
}

void imageBarrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspects, VkImageLayout previous,
    VkImageLayout next, std::uint32_t mip, std::uint32_t layer) {
    if (previous == next && !writeLayout(next)) return;
    imageBarrier(cmd, image, aspects, previous, next, mip, layer, syncFor(previous), syncFor(next));
}

VkSamplerAddressMode addressMode(SamplerAddressMode mode) {
    switch (mode) {
    case SamplerAddressMode::MirroredRepeat: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case SamplerAddressMode::ClampToEdge: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case SamplerAddressMode::ClampToBorder: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

VkFilter filter(TexelFilter tap) { return tap == TexelFilter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; }

} // 匿名命名空间结束

VkFormat vulkanFormat(TextureFormat format) {
    switch (format) {
    case TextureFormat::R8_UNorm: return VK_FORMAT_R8_UNORM;
    case TextureFormat::RGBA8_UNorm: return VK_FORMAT_R8G8B8A8_UNORM;
    case TextureFormat::RGBA8_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
    case TextureFormat::BGRA8_UNorm: return VK_FORMAT_B8G8R8A8_UNORM;
    case TextureFormat::BGRA8_SRGB: return VK_FORMAT_B8G8R8A8_SRGB;
    case TextureFormat::RG16_Float: return VK_FORMAT_R16G16_SFLOAT;
    case TextureFormat::RGBA16_Float: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case TextureFormat::RGBA32_Float: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case TextureFormat::D24_UNorm: return VK_FORMAT_X8_D24_UNORM_PACK32;
    case TextureFormat::D24_UNorm_S8_UInt: return VK_FORMAT_D24_UNORM_S8_UINT;
    }
    return VK_FORMAT_UNDEFINED;
}

void VulkanRenderContext::State::defer(std::function<void()> release) {
    if (recording || submitted) deferred.push_back(std::move(release));
    else release();
}

void VulkanRenderContext::State::collect() {
    for (const auto& release : deferred) release();
    deferred.clear();
}

std::uint32_t VulkanRenderContext::State::memoryType(std::uint32_t mask, VkMemoryPropertyFlags flags) const {
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    for (std::uint32_t index = 0; index < properties.memoryTypeCount; ++index) {
        if ((mask & (1u << index)) && (properties.memoryTypes[index].propertyFlags & flags) == flags) return index;
    }
    throw std::runtime_error("No Vulkan memory type meets the resource requirements.");
}

VulkanBuffer VulkanRenderContext::State::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, const void* data) {
    VkBufferCreateInfo create{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    create.size = size;
    create.usage = usage;
    VulkanBuffer result;
    requireVulkan(vkCreateBuffer(device, &create, nullptr, &result.buffer), "Create Vulkan buffer");
    try {
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, result.buffer, &requirements);
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = memoryType(requirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VkDeviceMemory memory = VK_NULL_HANDLE;
        requireVulkan(vkAllocateMemory(device, &allocation, nullptr, &memory), "Allocate Vulkan buffer");
        result.memory = memory;
        requireVulkan(vkBindBufferMemory(device, result.buffer, result.memory, 0), "Bind Vulkan buffer memory");
        if (data) {
            void* mapped = nullptr;
            requireVulkan(vkMapMemory(device, result.memory, 0, size, 0, &mapped), "Map Vulkan buffer");
            std::memcpy(mapped, data, static_cast<std::size_t>(size));
            vkUnmapMemory(device, result.memory);
        }
        return result;
    }
    catch (...) {
        destroyBuffer(result);
        throw;
    }
}

static void releaseBuffer(VkDevice device, VulkanBuffer buffer) noexcept {
    if (buffer.buffer) vkDestroyBuffer(device, buffer.buffer, nullptr);
    if (buffer.memory) vkFreeMemory(device, buffer.memory, nullptr);
}

void VulkanRenderContext::State::destroyBuffer(VulkanBuffer buffer) {
    defer([logical = device, buffer] { releaseBuffer(logical, buffer); });
}

std::optional<ComputeCapabilities> VulkanRenderContext::computeCapabilities() const {
    return state_->compute;
}

bool VulkanRenderContext::supportsStorageImageFormat(TextureFormat format) const {
    const auto& s = *state_;
    if (!s.compute || !s.compute->maxStorageImagesPerStage || !storageImageFormat(format)) return false;
    VkFormatProperties supported{};
    vkGetPhysicalDeviceFormatProperties(s.physical, vulkanFormat(format), &supported);
    return (supported.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
}

bool VulkanRenderContext::supportsStorageImageFormat(TextureFormat format, TextureKind kind) const {
    if (!supportsStorageImageFormat(format)) return false;
    if (kind == TextureKind::TwoD) return true;
    VkImageFormatProperties supported{};
    return kind == TextureKind::ThreeD && vkGetPhysicalDeviceImageFormatProperties(state_->physical, vulkanFormat(format),
        VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_STORAGE_BIT, 0, &supported) == VK_SUCCESS;
}

std::unique_ptr<Buffer> VulkanRenderContext::createBuffer(const BufferDesc& desc, const void* initialData) {
    auto& s = *state_;
    const bool storage = hasUsage(desc.usage, BufferUsage::Storage);
    if (!s.device || s.rendering || !desc.byteSize || !validBufferUsage(desc.usage) || (storage && !s.compute)) return {};
    VkBufferUsageFlags usage = 0;
    if (storage) usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (hasUsage(desc.usage, BufferUsage::Indirect)) usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    try {
        auto buffer = std::make_unique<State::BufferResource>(s, desc);
        buffer->native = s.createBuffer(desc.byteSize, usage, initialData);
        return buffer;
    } catch (const std::exception& error) {
        Logger::Error("Vulkan buffer creation failed. name=" + desc.debugName + ", reason=" + error.what());
        return {};
    }
}

namespace {
struct BufferScope {
    VkPipelineStageFlags2 stage;
    VkAccessFlags2 access;
};

BufferScope bufferScope(BufferAccess access) {
    switch (access) {
    case BufferAccess::Undefined: return {VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE};
    case BufferAccess::HostRead: return {VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
    case BufferAccess::IndirectRead: return {VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT};
    case BufferAccess::StorageRead: return {VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT};
    case BufferAccess::FragmentStorageRead: return {VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT};
    case BufferAccess::StorageWrite: return {VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
    case BufferAccess::StorageReadWrite:
        return {VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
    }
    return {VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE};
}
}

bool VulkanRenderContext::transitionBuffer(const Buffer& buffer, BufferRange range, BufferAccess previous, BufferAccess next) {
    auto& s = *state_;
    const auto* native = dynamic_cast<const State::BufferResource*>(&buffer);
    if (!native || &native->owner != &s || !s.recording || s.rendering ||
        !validBufferTransition(buffer, range, previous, next)) return false;
    if (previous == BufferAccess::Undefined || (previous == next && !writesStorage(previous))) return true;

    auto source = bufferScope(previous);
    const auto destination = bufferScope(next);
    // 切换消费者时，同时让更早的计算写入对新访问可见。
    if (hasUsage(buffer.desc().usage, BufferUsage::Storage) && (!isStorageAccess(previous) || !isStorageAccess(next))) {
        source.stage |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        source.access |= VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    }
    VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    barrier.srcStageMask = source.stage;
    barrier.srcAccessMask = source.access;
    barrier.dstStageMask = destination.stage;
    barrier.dstAccessMask = destination.access;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = native->native.buffer;
    barrier.offset = range.offset;
    barrier.size = range.byteSize;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.bufferMemoryBarrierCount = 1;
    dependency.pBufferMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(s.frame, &dependency);
    return true;
}

std::uint32_t VulkanRenderContext::maxFragmentStorageBuffers() const {
    return state_->compute ? state_->compute->maxStorageBuffersPerStage : 0;
}

std::size_t VulkanRenderContext::maxUniformBlockBytes() const {
    return static_cast<std::size_t>(state_->uniformRange);
}

bool VulkanRenderContext::bindFragmentStorageBuffers(const std::vector<StorageBufferBinding>& bindings) {
    auto& s = *state_;
    if (!s.rendering || !s.compute || !validStorageBufferBindings(*s.compute, bindings)) return false;
    for (const auto& binding : bindings) {
        const auto* native = dynamic_cast<const State::BufferResource*>(binding.buffer);
        if (!native || &native->owner != &s) return false;
    }
    s.fragmentStorage.reserve(s.fragmentStorage.size() + bindings.size());
    for (const auto& binding : bindings) {
        const auto existing = std::find_if(s.fragmentStorage.begin(), s.fragmentStorage.end(), [&](const auto& old) {
            return old.binding == binding.binding;
        });
        if (existing == s.fragmentStorage.end()) s.fragmentStorage.push_back(binding);
        else *existing = binding;
    }
    return true;
}

bool VulkanRenderContext::readBuffer(const Buffer& buffer, BufferRange range, void* destination) {
    auto& s = *state_;
    const auto* native = dynamic_cast<const State::BufferResource*>(&buffer);
    if (!native || &native->owner != &s || s.recording || !destination || !buffer.contains(range) ||
        buffer.desc().hostAccess != BufferHostAccess::Readback) return false;
    try {
        if (s.submitted) requireVulkan(vkWaitForFences(s.device, 1, &s.fence, VK_TRUE, UINT64_MAX), "Wait for Vulkan buffer readback");
        // 将分配从起点映射，调用方的字节偏移无需满足 Vulkan 的映射对齐限制。
        void* mapped = nullptr;
        requireVulkan(vkMapMemory(s.device, native->native.memory, 0, VK_WHOLE_SIZE, 0, &mapped), "Map Vulkan readback buffer");
        std::memcpy(destination, static_cast<const unsigned char*>(mapped) + range.offset, range.byteSize);
        vkUnmapMemory(s.device, native->native.memory);
        return true;
    } catch (const std::exception& error) {
        Logger::Error("Vulkan buffer readback failed. name=" + buffer.desc().debugName + ", reason=" + error.what());
        return false;
    }
}

void VulkanRenderContext::State::submitUpload(const std::function<void(VkCommandBuffer)>& encode, VkFence completion) {
    VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocation.commandPool = commands;
    allocation.commandBufferCount = 1;
    VkCommandBuffer command = VK_NULL_HANDLE;
    requireVulkan(vkAllocateCommandBuffers(device, &allocation, &command), "Allocate Vulkan upload commands");
    try {
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        requireVulkan(vkBeginCommandBuffer(command, &begin), "Begin Vulkan upload");
        encode(command);
        requireVulkan(vkEndCommandBuffer(command), "Finish Vulkan upload");
        VkCommandBufferSubmitInfo buffer{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        buffer.commandBuffer = command;
        VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        submit.commandBufferInfoCount = 1;
        submit.pCommandBufferInfos = &buffer;
        requireVulkan(vkQueueSubmit2(queue, 1, &submit, completion), "Submit Vulkan upload");
        if (completion) {
            const auto status = waitForUploadRetirement(
                [&] { return vkWaitForFences(device, 1, &completion, VK_TRUE, UINT64_MAX); },
                [&] { return vkGetFenceStatus(device, completion); });
            requireVulkan(status, "Wait for Vulkan upload fence");
        } else {
            requireVulkan(vkQueueWaitIdle(queue), "Wait for Vulkan upload");
        }
    }
    catch (...) {
        vkFreeCommandBuffers(device, commands, 1, &command);
        throw;
    }
    vkFreeCommandBuffers(device, commands, 1, &command);
}

VulkanRenderContext::State::Texture::~Texture() {
    auto logical = owner.device;
    auto ownedImage = ownsImage ? image : VK_NULL_HANDLE;
    auto ownedMemory = memory;
    auto samplerHandle = sampler;
    auto sampleView = sampledView;
    auto attachmentViews = std::move(views);
    auto release = [logical, ownedImage, ownedMemory, samplerHandle, sampleView,
        attachmentViews = std::move(attachmentViews)] {
        for (const auto& view : attachmentViews) vkDestroyImageView(logical, view.second, nullptr);
        if (sampleView) vkDestroyImageView(logical, sampleView, nullptr);
        if (samplerHandle) vkDestroySampler(logical, samplerHandle, nullptr);
        if (ownedImage) vkDestroyImage(logical, ownedImage, nullptr);
        if (ownedMemory) vkFreeMemory(logical, ownedMemory, nullptr);
    };
    if (unpublishedUpload) release();
    else owner.defer(std::move(release));
}

VkImageAspectFlags VulkanRenderContext::State::Texture::aspects() const { return imageAspects(desc().format); }

VkImageView VulkanRenderContext::State::Texture::view(std::uint32_t mip, std::uint32_t layer) {
    const auto key = subresourceIndex(mip, layer);
    const auto found = views.find(key);
    if (found != views.end()) return found->second;
    // 三维存储视图以整个 mip 作为一个子资源，数组层始终为 0。
    const auto viewType = desc().kind == TextureKind::ThreeD ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
    const auto nativeView = createView(owner.device, image, format, viewType, aspects(), mip, 1, layer, 1);
    views.emplace(key, nativeView);
    return nativeView;
}

std::optional<RenderDeviceInfo> VulkanRenderContext::deviceInfo() const {
    const auto& state = *state_;
    if (!state.device) return std::nullopt;
    VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 device{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    device.pNext = &driver;
    vkGetPhysicalDeviceProperties2(state.physical, &device);
    const auto& properties = device.properties;
    // driverVersion 由厂商自行编码，保留原始值和驱动提供的文本以便诊断。
    std::string description = driver.driverName;
    if (driver.driverInfo[0]) description += std::string(" ") + driver.driverInfo;
    description += " (driverVersion=" + std::to_string(properties.driverVersion) + ")";
    ComputeWorkGroupLimits compute;
    for (std::size_t axis = 0; axis < compute.maxGroupCount.size(); ++axis) {
        compute.maxGroupCount[axis] = properties.limits.maxComputeWorkGroupCount[axis];
        compute.maxGroupSize[axis] = properties.limits.maxComputeWorkGroupSize[axis];
    }
    compute.maxInvocationsPerGroup = properties.limits.maxComputeWorkGroupInvocations;
    VkPhysicalDeviceFeatures features{};
    vkGetPhysicalDeviceFeatures(state.physical, &features);
    return RenderDeviceInfo{properties.deviceName, VK_API_VERSION_MAJOR(properties.apiVersion),
        VK_API_VERSION_MINOR(properties.apiVersion), description, properties.limits.maxImageDimension2D,
        (std::min)(properties.limits.maxColorAttachments, properties.limits.maxFragmentOutputAttachments), compute,
        features.independentBlend == VK_TRUE};
}

bool VulkanRenderContext::supportsAttachmentSamples(TextureFormat format, TextureUsage usage, std::uint32_t samples) const {
    TextureDesc desc;
    desc.format = format;
    desc.usage = usage;
    desc.samples = samples;
    const bool depth = imageAspects(format) != VK_IMAGE_ASPECT_COLOR_BIT;
    if (!validTextureSamples(desc, false) ||
        hasUsage(usage, TextureUsage::ColorAttachment) == depth ||
        hasUsage(usage, TextureUsage::DepthStencilAttachment) != depth) return false;
    VkImageFormatProperties supported{};
    return vkGetPhysicalDeviceImageFormatProperties(state_->physical, vulkanFormat(format), VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_OPTIMAL, imageUsage(desc, false), 0, &supported) == VK_SUCCESS &&
        (supported.sampleCounts & vulkanSamples(samples));
}

bool VulkanRenderContext::supportsColorAttachmentBlend(TextureFormat format) const {
    if (!state_->physical || imageAspects(format) != VK_IMAGE_ASPECT_COLOR_BIT) return false;
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(state_->physical, vulkanFormat(format), &properties);
    return (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) != 0;
}

class VulkanRenderContext::PendingTexture final : public TextureUpload {
public:
    explicit PendingTexture(State& owner) : TextureUpload(nullptr), state(owner) {}
    ~PendingTexture() override {
        if (submitted && !completed && !lost) {
            const auto status = waitForUploadRetirement(
                [&] { return vkWaitForFences(state.device, 1, &fence, VK_TRUE, UINT64_MAX); },
                [&] { return vkGetFenceStatus(state.device, fence); });
            if (status == VK_ERROR_DEVICE_LOST) std::fputs("Device lost during texture retirement.\n", stderr);
        }
        // 未领取的纹理与暂存只由本次提交使用，不进入普通帧延迟销毁队列。
        if (texture_) static_cast<State::Texture&>(*texture_).unpublishedUpload = true;
        if (command) vkFreeCommandBuffers(state.device, state.commands, 1, &command);
        if (fence) vkDestroyFence(state.device, fence, nullptr);
        releaseBuffer(state.device, staging);
        state.uploadStagingBytes -= bytes;
    }

    bool ready() const override {
        if (completed) return true;
        const auto status = vkGetFenceStatus(state.device, fence);
        if (status == VK_NOT_READY) return false;
        lost = status == VK_ERROR_DEVICE_LOST;
        requireVulkan(status, "Poll Vulkan texture upload");
        completed = true;
        return true;
    }
    bool deviceLost() const noexcept override { return lost; }
    std::size_t stagingBytes() const noexcept override { return bytes; }

    void begin(VulkanBuffer buffer, std::size_t size) {
        staging = buffer;
        bytes = size;
        state.uploadStagingBytes += bytes;
        VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocation.commandPool = state.commands;
        allocation.commandBufferCount = 1;
        requireVulkan(vkAllocateCommandBuffers(state.device, &allocation, &command), "Allocate texture upload");
        VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        requireVulkan(vkBeginCommandBuffer(command, &beginInfo), "Begin texture upload");
    }

    void submit(std::unique_ptr<Texture2D> texture) {
        texture_ = std::move(texture);
        requireVulkan(vkEndCommandBuffer(command), "End texture upload");
        VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkFence created = VK_NULL_HANDLE;
        requireVulkan(vkCreateFence(state.device, &info, nullptr, &created), "Create texture upload fence");
        fence = created;
        VkCommandBufferSubmitInfo buffer{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        buffer.commandBuffer = command;
        VkSubmitInfo2 submission{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        submission.commandBufferInfoCount = 1;
        submission.pCommandBufferInfos = &buffer;
        requireVulkan(vkQueueSubmit2(state.queue, 1, &submission, fence), "Submit texture upload");
        submitted = true;
    }

    VkCommandBuffer command = VK_NULL_HANDLE;
private:
    State& state;
    VkFence fence = VK_NULL_HANDLE;
    VulkanBuffer staging;
    std::size_t bytes = 0;
    bool submitted = false;
    mutable bool completed = false;
    mutable bool lost = false;
};

std::size_t VulkanRenderContext::uploadStagingBytes() const { return state_->uploadStagingBytes; }

std::unique_ptr<TextureUpload> VulkanRenderContext::submitTexture(const TextureDesc& desc, const TextureUpload2D& data) {
    auto pending = std::make_unique<PendingTexture>(*state_);
    auto texture = createTextureImpl(desc, &data, pending.get());
    if (!texture) return {};
    try {
        pending->submit(std::move(texture));
    } catch (const std::exception& error) {
        Logger::Error("Vulkan texture submission failed. texture=" + desc.debugName + ", reason=" + error.what());
        return {};
    }
    return pending;
}

std::unique_ptr<Texture2D> VulkanRenderContext::createTexture(const TextureDesc& desc, const TextureUpload2D* upload) {
    return createTextureImpl(desc, upload, nullptr);
}

std::unique_ptr<Texture2D> VulkanRenderContext::createTextureImpl(const TextureDesc& desc,
    const TextureUpload2D* upload, PendingTexture* pending) {
    auto& s = *state_;
    std::unique_ptr<State::Texture> texture(new State::Texture(s, desc));
    texture->unpublishedUpload = pending != nullptr;
    try {
        const auto levelCount = textureMipCount(desc);
        const bool cube = desc.kind == TextureKind::Cube;
        const bool volume = desc.kind == TextureKind::ThreeD;
        const auto maxExtent = largestTextureExtent(desc);
        if (!validTextureSamples(desc, upload != nullptr)) {
            throw std::runtime_error("Invalid Vulkan texture usage, upload or sample count.");
        }
        const bool storage = hasUsage(desc.usage, TextureUsage::Storage);
        if (storage && (!validStorageImageDesc(desc) || !supportsStorageImageFormat(desc.format, desc.kind))) return {};
        if (!desc.width || !desc.height || levelCount > 32 || maxExtent >> (levelCount - 1) == 0 ||
            (cube && (desc.width != desc.height || upload))) {
            throw std::runtime_error("Invalid Vulkan texture extent, mip count or cube upload.");
        }
        texture->format = vulkanFormat(desc.format);
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
        info.imageType = volume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
        info.format = texture->format;
        info.extent = {desc.width, desc.height, desc.depth};
        info.mipLevels = levelCount;
        info.arrayLayers = layers(desc);
        info.samples = vulkanSamples(desc.samples);
        info.usage = imageUsage(desc, upload != nullptr);
        VkImageFormatProperties supported{};
        requireVulkan(vkGetPhysicalDeviceImageFormatProperties(s.physical, info.format, info.imageType,
            info.tiling, info.usage, info.flags, &supported), "Check Vulkan texture format");
        if (desc.width > supported.maxExtent.width || desc.height > supported.maxExtent.height || desc.depth > supported.maxExtent.depth ||
            levelCount > supported.maxMipLevels || info.arrayLayers > supported.maxArrayLayers ||
            !(supported.sampleCounts & info.samples)) {
            throw std::runtime_error("Vulkan texture extent or sample count exceeds the device limits.");
        }
        requireVulkan(vkCreateImage(s.device, &info, nullptr, &texture->image), "Create Vulkan image");
        texture->ownsImage = true;
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(s.device, texture->image, &requirements);
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = s.memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        requireVulkan(vkAllocateMemory(s.device, &allocation, nullptr, &texture->memory), "Allocate Vulkan image");
        requireVulkan(vkBindImageMemory(s.device, texture->image, texture->memory, 0), "Bind Vulkan image memory");
        texture->layouts.resize(levelCount * info.arrayLayers, VK_IMAGE_LAYOUT_UNDEFINED);
        if (storage) texture->storageAccesses.resize(texture->layouts.size(), TextureAccess::Undefined);

        if (hasUsage(desc.usage, TextureUsage::Sampled)) {
            const auto sampleAspect = texture->aspects() & ~VK_IMAGE_ASPECT_STENCIL_BIT;
            const auto viewType = cube ? VK_IMAGE_VIEW_TYPE_CUBE : volume ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
            texture->sampledView = createView(s.device, texture->image, texture->format, viewType, sampleAspect, 0, levelCount, 0, info.arrayLayers);
            VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
            sampler.magFilter = filter(desc.sampler.magFilter);
            sampler.minFilter = filter(desc.sampler.minFilter);
            sampler.mipmapMode = desc.sampler.mipmapMode == MipmapMode::Linear ?
                VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
            sampler.addressModeU = sampler.addressModeW = addressMode(desc.sampler.addressMode);
            sampler.addressModeV = addressMode(desc.sampler.wrapV());
            sampler.borderColor = desc.sampler.borderColor.a == 0.0f ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK :
                (desc.sampler.borderColor.r > 0.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK);
            // 禁用 mip 时保留正 LOD 以选择缩小过滤。最近 mip 仍将 0.25 舍入到基础级。
            sampler.maxLod = desc.sampler.mipmapMode == MipmapMode::None ? .25f : static_cast<float>(levelCount - 1);
            requireVulkan(vkCreateSampler(s.device, &sampler, nullptr, &texture->sampler), "Create Vulkan sampler");
        }

        if (upload) {
            if (!(texture->aspects() & VK_IMAGE_ASPECT_COLOR_BIT)) {
                throw std::runtime_error("Client upload of a Vulkan depth texture is unsupported.");
            }
            const auto row = desc.width * texelBytes(desc.format);
            const auto pitch = upload->rowPitchBytes ? upload->rowPitchBytes : row;
            if (!upload->pixels || pitch < row || upload->sizeBytes < row ||
                desc.height - 1 > (upload->sizeBytes - row) / pitch) {
                throw std::runtime_error("Vulkan texture upload span does not cover the image.");
            }
            std::vector<std::uint8_t> pixels(row * desc.height);
            const auto* bytes = static_cast<const std::uint8_t*>(upload->pixels);
            for (std::uint32_t y = 0; y < desc.height; ++y) {
                std::memcpy(pixels.data() + row * y, bytes + pitch * y, row);
            }
            const auto staging = s.createBuffer(pixels.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, pixels.data());
            const auto uploadedLayout = hasUsage(desc.usage, TextureUsage::Sampled)
                ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            const auto copyPixels = [&](VkCommandBuffer command) {
                imageBarrier(command, texture->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 0);
                VkBufferImageCopy copy{};
                copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                copy.imageExtent = info.extent;
                vkCmdCopyBufferToImage(command, staging.buffer, texture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
                if (uploadedLayout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
                    imageBarrier(command, texture->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        uploadedLayout, 0, 0);
                }
            };
            if (pending) {
                pending->begin(staging, pixels.size());
                copyPixels(pending->command);
            } else {
                try {
                    s.submitUpload(copyPixels);
                } catch (...) {
                    s.destroyBuffer(staging);
                    throw;
                }
                s.destroyBuffer(staging);
            }
            texture->layouts[0] = uploadedLayout;
            if (levelCount > 1 && !generateMipmapsImpl(*texture, pending ? pending->command : VK_NULL_HANDLE))
                return nullptr;
        }
        texture->unpublishedUpload = false;
        return std::move(texture);
    }
    catch (const std::exception& error) {
        Logger::Error("Vulkan texture creation failed. texture=" + desc.debugName + ", reason=" + error.what());
        return nullptr;
    }
}

class VulkanRenderContext::TimestampTimer final : public FrameGpuTimer {
public:
    TimestampTimer(State& owner, TimestampProperties properties, bool isolatePass)
        : owner_(owner), properties_(properties), isolatePass_(isolatePass) {
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount = static_cast<std::uint32_t>(2 * pending_.size());
        if (vkCreateQueryPool(owner_.device, &info, nullptr, &queries_) != VK_SUCCESS) queries_ = VK_NULL_HANDLE;
    }
    ~TimestampTimer() override {
        if (queries_) owner_.defer([device = owner_.device, queries = queries_] {
            vkDestroyQueryPool(device, queries, nullptr);
        });
    }
    bool isValid() const { return queries_ != VK_NULL_HANDLE; }

    bool begin(std::uint64_t tag) override {
        if (!owner_.recording || owner_.rendering || pendingCount_ == pending_.size()) return false;
        const auto slot = writeSlot();
        if (active_ && pending_[slot].submission == owner_.frameSubmission) return false;
        pending_[slot] = {tag, false, owner_.frameSubmission};
        const auto query = static_cast<std::uint32_t>(2 * slot);
        vkCmdResetQueryPool(owner_.frame, queries_, query, 2);
        writeTimestamp(query, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT);
        active_ = true;
        return true;
    }

    void end(bool keepSample) override {
        if (!active_ || !owner_.recording || owner_.rendering) return;
        const auto slot = writeSlot();
        if (pending_[slot].submission != owner_.frameSubmission) return;
        const auto query = static_cast<std::uint32_t>(2 * slot + 1);
        writeTimestamp(query, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);
        pending_[slot].keep = keepSample;
        ++pendingCount_;
        active_ = false;
    }

    std::optional<FrameGpuTime> poll() override {
        while (pendingCount_) {
            const auto& entry = pending_[readSlot_];
            const bool currentBatch = entry.submission == owner_.frameSubmission;
            if (!entry.submission->submitted) {
                if (currentBatch) return std::nullopt;
                pop();
                continue;
            }
            // 同一查询槽可能仍显示上次结果。确认本次提交已越过重置和写入后才查询。
            // 新批次开始时已等待旧批次，此处只对最近一批查询 fence 状态。
            if (currentBatch && vkGetFenceStatus(owner_.device, owner_.fence) != VK_SUCCESS) return std::nullopt;
            if (!entry.keep) {
                pop();
                continue;
            }
            std::uint64_t ticks[2]{};
            const auto result = vkGetQueryPoolResults(owner_.device, queries_, static_cast<std::uint32_t>(2 * readSlot_),
                2, sizeof(ticks), ticks, sizeof(ticks[0]), VK_QUERY_RESULT_64_BIT);
            if (result == VK_NOT_READY) return std::nullopt;
            const auto tag = entry.tag;
            pop();
            if (result == VK_SUCCESS) return FrameGpuTime{tag, elapsedMilliseconds(ticks[0], ticks[1], properties_)};
        }
        return std::nullopt;
    }

private:
    void writeTimestamp(std::uint32_t index, VkPipelineStageFlags2 frameStage) const {
        const auto stage = isolatePass_ ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : frameStage;
        vkCmdWriteTimestamp2(owner_.frame, stage, queries_, index);
        if (!isolatePass_) return;

        // 时间戳先等此前的全部命令，再由纯执行依赖约束后续工作。仅诊断的独立阶段使用此边界。
        VkMemoryBarrier2 order{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        order.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        order.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &order;
        vkCmdPipelineBarrier2(owner_.frame, &dependency);
    }

    struct PendingMeasurement {
        std::uint64_t tag;
        bool keep;
        std::shared_ptr<const FrameSubmission> submission;
    };
    std::size_t writeSlot() const { return (readSlot_ + pendingCount_) % pending_.size(); }
    void pop() {
        pending_[readSlot_] = {};
        readSlot_ = (readSlot_ + 1) % pending_.size();
        --pendingCount_;
    }
    State& owner_;
    TimestampProperties properties_;
    bool isolatePass_ = false;
    VkQueryPool queries_ = VK_NULL_HANDLE;
    std::array<PendingMeasurement, 4> pending_{};
    std::size_t readSlot_ = 0;
    std::size_t pendingCount_ = 0;
    bool active_ = false;
};

std::unique_ptr<FrameGpuTimer> VulkanRenderContext::createFrameGpuTimer() {
    return createTimestampTimer(false);
}

std::unique_ptr<FrameGpuTimer> VulkanRenderContext::createPassGpuTimer() {
    return createTimestampTimer(true);
}

std::unique_ptr<FrameGpuTimer> VulkanRenderContext::createTimestampTimer(bool isolatePass) {
    auto& s = *state_;
    if (!s.device) return {};
    const auto properties = queryTimestampProperties(s.physical, s.queueFamily);
    if (!properties.bits) return {};
    auto timer = std::make_unique<TimestampTimer>(s, properties, isolatePass);
    if (!timer->isValid()) return {};
    return timer;
}

bool VulkanRenderContext::beginGpuTiming() {
    auto& s = *state_;
    if (!s.recording || s.rendering || s.timingActive || s.timingFinished) return false;
    if (!s.timingQueries) {
        const auto properties = queryTimestampProperties(s.physical, s.queueFamily);
        s.timestampBits = properties.bits;
        if (!s.timestampBits) return false;
        s.timestampNanoseconds = properties.nanoseconds;
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount = 2;
        requireVulkan(vkCreateQueryPool(s.device, &info, nullptr, &s.timingQueries), "Create Vulkan timestamp queries");
    }
    vkCmdResetQueryPool(s.frame, s.timingQueries, 0, 2);
    vkCmdWriteTimestamp2(s.frame, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, s.timingQueries, 0);
    s.timingActive = true;
    return true;
}

void VulkanRenderContext::endGpuTiming() {
    auto& s = *state_;
    if (!s.recording || s.rendering || !s.timingActive) return;
    vkCmdWriteTimestamp2(s.frame, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, s.timingQueries, 1);
    s.timingActive = false;
    s.timingFinished = true;
}

bool VulkanRenderContext::readGpuMilliseconds(double& milliseconds) const {
    const auto& s = *state_;
    if (s.recording || !s.timingFinished) return false;
    std::uint64_t ticks[2]{};
    requireVulkan(vkGetQueryPoolResults(s.device, s.timingQueries, 0, 2, sizeof(ticks), ticks, sizeof(ticks[0]),
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), "Read Vulkan timestamp queries");
    milliseconds = elapsedMilliseconds(ticks[0], ticks[1], {s.timestampBits, s.timestampNanoseconds});
    return true;
}

glm::vec4 VulkanRenderContext::readColorPixel(const Texture2D& source, std::uint32_t x, std::uint32_t y) {
    if (x >= source.width() || y >= source.height()) throw std::out_of_range("Vulkan readback pixel is outside the texture.");
    return readColorRegion(source, {static_cast<int>(x), static_cast<int>(y)}, {1, 1}).front();
}

bool VulkanRenderContext::recordWindowReadback() {
    auto& s = *state_;
    if (!s.recording || s.rendering || !s.windowReadbackSupported || s.windowReadback.buffer) return false;
    auto& image = *s.images.at(s.imageIndex);
    auto& layout = image.layouts.front();
    if (layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) return false;
    const auto bytes = VkDeviceSize(image.width()) * image.height() * 4;
    if (bytes > std::numeric_limits<std::size_t>::max()) return false;
    s.windowReadback = s.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nullptr);
    s.windowReadbackSubmission = s.frameSubmission;
    s.readbackExtent = {image.width(), image.height()};
    s.readbackFormat = image.format;
    s.windowReadbackPresented = false;
    imageBarrier(s.frame, image.image, VK_IMAGE_ASPECT_COLOR_BIT, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 0);
    layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {image.width(), image.height(), 1};
    vkCmdCopyImageToBuffer(s.frame, image.image, layout, s.windowReadback.buffer, 1, &copy);

    VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = s.windowReadback.buffer;
    barrier.size = bytes;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.bufferMemoryBarrierCount = 1;
    dependency.pBufferMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(s.frame, &dependency);
    return true;
}

std::optional<VulkanWindowPixels> VulkanRenderContext::takeWindowReadback() {
    auto& s = *state_;
    if (s.recording || !s.windowReadback.buffer) return {};
    waitIdle();
    const auto buffer = std::exchange(s.windowReadback, {});
    s.windowReadbackSubmission.reset();
    if (!s.windowReadbackPresented) {
        s.destroyBuffer(buffer);
        return {};
    }
    try {
        const auto count = std::size_t(s.readbackExtent.width) * s.readbackExtent.height;
        VulkanWindowPixels frame{s.readbackExtent.width, s.readbackExtent.height, s.readbackFormat,
            std::vector<std::uint8_t>(count * 3)};
        void* mapped = nullptr;
        requireVulkan(vkMapMemory(s.device, buffer.memory, 0, count * 4, 0, &mapped), "Map Vulkan window readback");
        const auto* rgba = static_cast<const std::uint8_t*>(mapped);
        const bool bgra = s.readbackFormat == VK_FORMAT_B8G8R8A8_SRGB || s.readbackFormat == VK_FORMAT_B8G8R8A8_UNORM;
        for (std::size_t pixel = 0; pixel < count; ++pixel) {
            frame.rgb[pixel * 3] = rgba[pixel * 4 + (bgra ? 2 : 0)];
            frame.rgb[pixel * 3 + 1] = rgba[pixel * 4 + 1];
            frame.rgb[pixel * 3 + 2] = rgba[pixel * 4 + (bgra ? 0 : 2)];
        }
        vkUnmapMemory(s.device, buffer.memory);
        s.destroyBuffer(buffer);
        return frame;
    } catch (...) {
        s.destroyBuffer(buffer);
        throw;
    }
}

std::vector<glm::vec4> VulkanRenderContext::readColorPixels(const Texture2D& source) {
    return readColorRegion(source, {}, {source.width(), source.height()});
}

std::vector<glm::vec4> VulkanRenderContext::readColorRegion(const Texture2D& source, VkOffset2D origin, VkExtent2D extent) {
    auto& s = *state_;
    const auto* texture = dynamic_cast<const State::Texture*>(&source);
    const auto format = source.desc().format;
    if (!texture || &texture->owner != &s || s.recording || !texture->ownsImage ||
        !supportsColorReadback(format) ||
        source.desc().samples != 1 || !hasUsage(source.desc().usage, TextureUsage::ColorAttachment) ||
        texture->layouts.front() == VK_IMAGE_LAYOUT_UNDEFINED) {
        throw std::invalid_argument("Vulkan pixel readback requires a completed supported color attachment.");
    }
    const auto count = std::size_t(extent.width) * extent.height;
    std::vector<glm::vec4> result(count);
    waitIdle();
    const auto pixelBytes = texelBytes(format);
    const auto bytes = count * pixelBytes;
    const auto staging = s.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nullptr);
    try {
        s.submitUpload([&](VkCommandBuffer command) {
            const auto layout = texture->layouts.front();
            auto scope = layout == VK_IMAGE_LAYOUT_GENERAL
                ? storageImageSync(texture->storageAccesses.front()) : syncFor(layout);
            if (layout == VK_IMAGE_LAYOUT_GENERAL && hasUsage(texture->desc().usage, TextureUsage::TransferDestination)) {
                scope.stage |= VK_PIPELINE_STAGE_2_CLEAR_BIT;
                scope.access |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
            }
            const auto transfer = syncFor(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            imageBarrier(command, texture->image, VK_IMAGE_ASPECT_COLOR_BIT, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                0, 0, scope, transfer);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageOffset = {origin.x, origin.y, 0};
            copy.imageExtent = {extent.width, extent.height, 1};
            vkCmdCopyImageToBuffer(command, texture->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging.buffer, 1, &copy);
            imageBarrier(command, texture->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, layout,
                0, 0, transfer, scope);
            VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
            barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
            barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.buffer = staging.buffer;
            barrier.size = bytes;
            VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dependency.bufferMemoryBarrierCount = 1;
            dependency.pBufferMemoryBarriers = &barrier;
            vkCmdPipelineBarrier2(command, &dependency);
        });
        void* pixels = nullptr;
        requireVulkan(vkMapMemory(s.device, staging.memory, 0, bytes, 0, &pixels), "Map Vulkan image readback");
        const auto* pixel = static_cast<const std::uint8_t*>(pixels);
        for (auto& color : result) {
            if (format == TextureFormat::R8_UNorm) {
                color = glm::vec4(pixel[0] / 255.f, 0.f, 0.f, 1.f);
            } else if (format == TextureFormat::RG16_Float) {
                glm::uint32 packed = 0;
                std::memcpy(&packed, pixel, sizeof(packed));
                color = glm::vec4(glm::unpackHalf2x16(packed), 0.f, 1.f);
            } else if (format == TextureFormat::RGBA16_Float) {
                glm::uint64 packed = 0;
                std::memcpy(&packed, pixel, sizeof(packed));
                color = glm::unpackHalf4x16(packed);
            } else if (format == TextureFormat::RGBA32_Float) {
                std::memcpy(&color.x, pixel, pixelBytes);
            } else {
                color = glm::vec4(pixel[0], pixel[1], pixel[2], pixel[3]) / 255.f;
            }
            pixel += pixelBytes;
        }
        vkUnmapMemory(s.device, staging.memory);
    }
    catch (...) {
        s.destroyBuffer(staging);
        throw;
    }
    s.destroyBuffer(staging);
    return result;
}

bool VulkanRenderContext::generateMipmaps(const Texture2D& source) {
    return generateMipmapsImpl(source, VK_NULL_HANDLE);
}

bool VulkanRenderContext::generateMipmapsImpl(const Texture2D& source, VkCommandBuffer uploadCommand) {
    auto* texture = dynamic_cast<State::Texture*>(const_cast<Texture2D*>(&source));
    auto& s = *state_;
    if (!texture || &texture->owner != &s || texture->desc().kind == TextureKind::ThreeD ||
        texture->aspects() != VK_IMAGE_ASPECT_COLOR_BIT || s.rendering) return false;
    const auto levels = textureMipCount(texture->desc());
    if (levels < 2) return true;
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(s.physical, texture->format, &properties);
    const auto required = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if ((properties.optimalTilingFeatures & required) != required) {
        Logger::Error("Vulkan texture format does not support linear mip generation. texture=" + source.desc().debugName);
        return false;
    }
    const auto usage = texture->desc().usage;
    const auto finishMip = [&](VkCommandBuffer cmd, std::uint32_t mip, std::uint32_t layer) {
        const auto index = texture->subresourceIndex(mip, layer);
        auto& layout = texture->layouts[index];
        if (hasUsage(usage, TextureUsage::Sampled)) {
            imageBarrier(cmd, texture->image, texture->aspects(), layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, mip, layer);
            layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        } else if (hasUsage(usage, TextureUsage::Storage)) {
            // 中间 mip 已作为 blit 来源，仍要让生成该 mip 的传输写入对计算可见。
            auto sourceScope = syncFor(layout);
            sourceScope.access |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
            imageBarrier(cmd, texture->image, texture->aspects(), layout, VK_IMAGE_LAYOUT_GENERAL, mip, layer,
                sourceScope, storageImageSync(TextureAccess::StorageReadWrite));
            layout = VK_IMAGE_LAYOUT_GENERAL;
            texture->storageAccesses[index] = TextureAccess::StorageReadWrite;
        }
    };
    const auto encode = [&](VkCommandBuffer cmd) {
        for (std::uint32_t layer = 0; layer < layers(texture->desc()); ++layer) {
            for (std::uint32_t mip = 1; mip < levels; ++mip) {
                auto& before = texture->layouts[texture->subresourceIndex(mip - 1, layer)];
                auto& current = texture->layouts[texture->subresourceIndex(mip, layer)];
                imageBarrier(cmd, texture->image, texture->aspects(), before, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, mip - 1, layer);
                imageBarrier(cmd, texture->image, texture->aspects(), current, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, mip, layer);
                VkImageBlit blit{};
                blit.srcSubresource = {texture->aspects(), mip - 1, layer, 1};
                blit.dstSubresource = {texture->aspects(), mip, layer, 1};
                blit.srcOffsets[1] = {static_cast<int>(mipExtent(texture->width(), mip - 1)),
                    static_cast<int>(mipExtent(texture->height(), mip - 1)), 1};
                blit.dstOffsets[1] = {static_cast<int>(mipExtent(texture->width(), mip)),
                    static_cast<int>(mipExtent(texture->height(), mip)), 1};
                vkCmdBlitImage(cmd, texture->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, texture->image,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
                before = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                current = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                finishMip(cmd, mip - 1, layer);
            }
            finishMip(cmd, levels - 1, layer);
        }
    };
    if (uploadCommand) encode(uploadCommand);
    else if (s.recording) encode(s.frame);
    else s.submitUpload(encode);
    return true;
}

bool VulkanRenderContext::transitionTexture(const Texture2D& source, TextureAccess access,
    const TextureSubresourceRange& range) {
    auto& s = *state_;
    auto* texture = dynamic_cast<State::Texture*>(const_cast<Texture2D*>(&source));
    const auto levelCount = textureMipCount(source.desc());
    const auto layerCount = layers(source.desc());
    if (!texture || &texture->owner != &s || !s.recording || s.rendering ||
        range.firstMip >= levelCount || range.firstLayer >= layerCount) return false;
    if (access == TextureAccess::Present) {
        if (s.imageIndex >= s.images.size() || s.images[s.imageIndex].get() != texture) return false;
    } else if (!textureSupportsAccess(source.desc(), access)) return false;
    const auto mips = range.mipCount ? range.mipCount : levelCount - range.firstMip;
    const auto faces = range.layerCount ? range.layerCount : layerCount - range.firstLayer;
    if (mips > levelCount - range.firstMip || faces > layerCount - range.firstLayer) return false;
    VkImageLayout next = VK_IMAGE_LAYOUT_UNDEFINED;
    switch (access) {
    case TextureAccess::ShaderSample: next = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; break;
    case TextureAccess::ColorAttachment: next = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; break;
    case TextureAccess::DepthAttachment: next = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL; break;
    case TextureAccess::Present: next = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; break;
    case TextureAccess::ResolveSource: next = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; break;
    case TextureAccess::ResolveDestination: next = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; break;
    case TextureAccess::StorageRead:
    case TextureAccess::StorageWrite:
    case TextureAccess::StorageReadWrite:
    case TextureAccess::StorageOverwrite:
    case TextureAccess::StorageOverwriteWithClear:
        if (texture->storageAccesses.empty()) return false;
        next = VK_IMAGE_LAYOUT_GENERAL;
        break;
    default: return false;
    }
    for (auto layer = range.firstLayer; layer < range.firstLayer + faces; ++layer) {
        for (auto mip = range.firstMip; mip < range.firstMip + mips; ++mip) {
            const auto index = texture->subresourceIndex(mip, layer);
            auto& previous = texture->layouts[index];
            if (previous == VK_IMAGE_LAYOUT_GENERAL || next == VK_IMAGE_LAYOUT_GENERAL) {
                auto& storageAccess = texture->storageAccesses[index];
                if (previous != next || writesStorage(storageAccess) || writesStorage(access)) {
                    auto sourceScope = previous == VK_IMAGE_LAYOUT_GENERAL ? storageImageSync(storageAccess) : syncFor(previous);
                    const auto destination = next == VK_IMAGE_LAYOUT_GENERAL ? storageImageSync(access) : syncFor(next);
                    // 即使此前做过计算读取，退出 GENERAL 也要同步早先的图像写入。
                    if (previous == VK_IMAGE_LAYOUT_GENERAL && previous != next) {
                        sourceScope.access |= VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
                        if (hasUsage(source.desc().usage, TextureUsage::TransferDestination)) {
                            sourceScope.stage |= VK_PIPELINE_STAGE_2_CLEAR_BIT;
                            sourceScope.access |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
                        }
                    }
                    imageBarrier(s.frame, texture->image, texture->aspects(), previous, next, mip, layer, sourceScope, destination);
                }
                storageAccess = next == VK_IMAGE_LAYOUT_GENERAL ? access : TextureAccess::Undefined;
            } else {
                imageBarrier(s.frame, texture->image, texture->aspects(), previous, next, mip, layer);
            }
            previous = next;
        }
    }
    return true;
}

bool VulkanRenderContext::resolveColors(const FrameBufferInfo& source, const FrameBufferInfo& destination) {
    auto& s = *state_;
    const char* operation = "Vulkan color resolve";
    if (!s.recording || s.rendering || !compatibleColorResolve(source, destination) ||
        !checkErrors(operation)) return false;
    for (std::size_t i = 0; i < source.colorAttachments.size(); ++i) {
        const auto* src = dynamic_cast<const State::Texture*>(source.colorAttachments[i].texture);
        const auto* dst = dynamic_cast<const State::Texture*>(destination.colorAttachments[i].texture);
        if (!src || !dst || &src->owner != &s || &dst->owner != &s ||
            src->layouts.front() != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ||
            dst->layouts.front() != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) return false;
    }
    for (std::size_t i = 0; i < source.colorAttachments.size(); ++i) {
        const auto& src = static_cast<const State::Texture&>(*source.colorAttachments[i].texture);
        const auto& dst = static_cast<const State::Texture&>(*destination.colorAttachments[i].texture);
        VkImageResolve region{};
        region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.extent = {src.width(), src.height(), 1};
        vkCmdResolveImage(s.frame, src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }
    return checkErrors(operation);
}

void VulkanRenderContext::bindTexture(std::uint32_t slot, const Texture2D* texture, TextureKind kind) {
    auto& s = *state_;
    auto& slots = s.textureSlots(kind);
    if (slot >= slots.size()) throw std::out_of_range("Vulkan texture slot is out of range.");
    const auto* image = dynamic_cast<const State::Texture*>(texture);
    if (texture && (!image || &image->owner != &s || image->desc().kind != kind || !image->sampledView)) {
        Logger::Error("Vulkan texture does not match the sampler or device.");
        image = nullptr;
    }
    slots[slot] = image;
}

bool VulkanRenderContext::bindPassTexture2D(std::uint32_t slot, const Texture2D& texture) {
    return bindPassTexture(slot, texture, TextureKind::TwoD);
}

bool VulkanRenderContext::bindPassTexture3D(std::uint32_t slot, const Texture2D& texture) {
    return bindPassTexture(slot, texture, TextureKind::ThreeD);
}

bool VulkanRenderContext::bindPassTexture(std::uint32_t slot, const Texture2D& texture, TextureKind kind) {
    auto& s = *state_;
    auto& slots = s.textureSlots(kind);
    const auto* image = dynamic_cast<const State::Texture*>(&texture);
    if (!s.rendering || slot >= slots.size() || !image || &image->owner != &s ||
        image->desc().kind != kind || !image->sampledView) return false;

    auto& bindings = s.passTextures;
    const auto matches = [slot, kind](const auto& binding) { return binding.slot == slot && binding.kind == kind; };
    if (std::none_of(bindings.begin(), bindings.end(), matches)) bindings.push_back({slot, slots[slot], kind});
    slots[slot] = image;
    return true;
}

void VulkanRenderContext::restorePassTexture2D(std::uint32_t slot) noexcept {
    restorePassTexture(slot, TextureKind::TwoD);
}

void VulkanRenderContext::restorePassTexture3D(std::uint32_t slot) noexcept {
    restorePassTexture(slot, TextureKind::ThreeD);
}

void VulkanRenderContext::restorePassTexture(std::uint32_t slot, TextureKind kind) noexcept {
    auto& s = *state_;
    auto& bindings = s.passTextures;
    const auto found = std::find_if(bindings.begin(), bindings.end(), [slot, kind](const auto& binding) {
        return binding.slot == slot && binding.kind == kind;
    });
    if (found == bindings.end()) return;
    s.textureSlots(kind)[slot] = found->previous;
    bindings.erase(found);
}

bool VulkanRenderContext::prepareFramebuffer(FrameBufferInfo& framebuffer) {
    auto& s = *state_;
    if (framebuffer.resource) {
        const auto* attachments = dynamic_cast<const State::Attachments*>(framebuffer.resource.get());
        return attachments && &attachments->owner == &s;
    }
    std::unique_ptr<State::Attachments> attachments(new State::Attachments(s));
    try {
        const auto add = [&](Texture2D* source, const TextureSubresource& view, TextureUsage usage) -> State::Texture& {
            auto* image = dynamic_cast<State::Texture*>(source);
            if (!image || &image->owner != &s || !hasUsage(image->desc().usage, usage) ||
                view.mipLevel >= textureMipCount(image->desc()) || view.layer >= layers(image->desc())) {
                throw std::runtime_error("Vulkan attachment view refers to an invalid resource, mip or layer.");
            }
            const VkExtent2D extent{mipExtent(image->width(), view.mipLevel), mipExtent(image->height(), view.mipLevel)};
            if (!attachments->extent.width) {
                attachments->extent = extent;
                attachments->samples = vulkanSamples(image->desc().samples);
            }
            if (attachments->extent.width != extent.width || attachments->extent.height != extent.height ||
                attachments->samples != vulkanSamples(image->desc().samples)) {
                throw std::runtime_error("Vulkan attachment extents or sample counts do not match.");
            }
            return *image;
        };
        for (const auto& color : framebuffer.colorAttachments) {
            if (color.attachment != attachments->colors.size()) throw std::runtime_error("Vulkan color attachments must be consecutive.");
            auto& image = add(color.texture, color.subresource, TextureUsage::ColorAttachment);
            if (image.aspects() != VK_IMAGE_ASPECT_COLOR_BIT) throw std::runtime_error("Vulkan color attachment has a depth format.");
            attachments->colors.push_back(image.view(color.subresource.mipLevel, color.subresource.layer));
            attachments->colorFormats.push_back(image.format);
        }
        const auto& depth = framebuffer.depthStencilAttachment;
        if (depth.texture) {
            auto& image = add(depth.texture, depth.subresource, TextureUsage::DepthStencilAttachment);
            if (!(image.aspects() & VK_IMAGE_ASPECT_DEPTH_BIT) ||
                (depth.useStencil && !(image.aspects() & VK_IMAGE_ASPECT_STENCIL_BIT))) {
                throw std::runtime_error("Vulkan depth/stencil attachment format does not match the pass.");
            }
            attachments->depth = image.view(depth.subresource.mipLevel, depth.subresource.layer);
            attachments->depthFormat = image.format;
            if (depth.useStencil) attachments->stencilFormat = image.format;
        }
        if (!attachments->extent.width) throw std::runtime_error("Vulkan pass requires at least one attachment.");
        framebuffer.resource = std::move(attachments);
        return true;
    }
    catch (const std::exception& error) {
        Logger::Error(error.what());
        return false;
    }
}

bool VulkanRenderContext::beginRendering(FrameBufferInfo& framebuffer) {
    auto& s = *state_;
    if (!s.recording || s.rendering || !prepareFramebuffer(framebuffer)) return false;
    const auto& attachments = static_cast<const State::Attachments&>(*framebuffer.resource);
    RenderArea area;
    if (!resolveRenderArea(framebuffer.area, attachments.extent.width, attachments.extent.height, area)) {
        Logger::Error("Vulkan pass render area exceeds the attachment extent.");
        return false;
    }
    const auto rangeFor = [](const TextureSubresource& view) {
        TextureSubresourceRange range;
        range.firstMip = view.mipLevel;
        range.mipCount = 1;
        range.firstLayer = view.layer;
        range.layerCount = 1;
        return range;
    };
    std::vector<VkRenderingAttachmentInfo> colors;
    colors.reserve(attachments.colors.size());
    for (std::size_t index = 0; index < attachments.colors.size(); ++index) {
        const auto& color = framebuffer.colorAttachments[index];
        if (!transitionTexture(*color.texture, TextureAccess::ColorAttachment, rangeFor(color.subresource))) return false;
        VkRenderingAttachmentInfo info{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        info.imageView = attachments.colors[index];
        info.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        info.loadOp = color.action == AttachmentAction::Clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        info.storeOp = color.storeAction == AttachmentStoreAction::Discard ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
        std::memcpy(info.clearValue.color.float32, &color.clearColor.x, 4 * sizeof(float));
        colors.push_back(info);
    }
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    const auto& depthDesc = framebuffer.depthStencilAttachment;
    if (attachments.depth) {
        if (!transitionTexture(*depthDesc.texture, TextureAccess::DepthAttachment, rangeFor(depthDesc.subresource))) return false;
        depth.imageView = attachments.depth;
        depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depth.loadOp = depthDesc.action == AttachmentAction::Clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        depth.storeOp = depthDesc.storeAction == AttachmentStoreAction::Discard ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
        depth.clearValue.depthStencil = {static_cast<float>(depthDesc.depthClearValue), depthDesc.stencilClearValue};
    }
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea.offset = {area.x, area.y};
    info.renderArea.extent = {static_cast<std::uint32_t>(area.width), static_cast<std::uint32_t>(area.height)};
    info.layerCount = 1;
    info.colorAttachmentCount = static_cast<std::uint32_t>(colors.size());
    info.pColorAttachments = colors.data();
    info.pDepthAttachment = attachments.depth ? &depth : nullptr;
    info.pStencilAttachment = attachments.stencilFormat != VK_FORMAT_UNDEFINED ? &depth : nullptr;
    vkCmdBeginRendering(s.frame, &info);
    const auto width = static_cast<float>(area.width);
    const auto height = static_cast<float>(area.height);
    s.presenting = std::any_of(framebuffer.colorAttachments.begin(), framebuffer.colorAttachments.end(),
        [](const ColorAttachment& color) { return !static_cast<const State::Texture&>(*color.texture).ownsImage; });
    // 中间纹理沿用引擎左下角为原点的 UV 约定，窗口表面按从上到下的顺序排列各行。
    const VkViewport viewport{static_cast<float>(area.x), area.y + (s.presenting ? height : 0.f),
        width, s.presenting ? -height : height, 0, 1};
    vkCmdSetViewport(s.frame, 0, 1, &viewport);
    vkCmdSetScissor(s.frame, 0, 1, &info.renderArea);
    s.active = &attachments;
    s.activeFramebuffer = &framebuffer;
    s.fragmentStorage.clear();
    s.rendering = true;
    s.pipeline.shader = nullptr;
    return true;
}

void VulkanRenderContext::endRendering() {
    auto& s = *state_;
    if (!s.rendering) return;
    vkCmdEndRendering(s.frame);
    s.rendering = false;
    for (const auto& binding : s.passTextures) s.textureSlots(binding.kind)[binding.slot] = binding.previous;
    s.passTextures.clear();
    s.fragmentStorage.clear();
    const auto readAfterWrite = [&](const Texture2D* texture, const TextureSubresource& view) {
        if (!texture || !hasUsage(texture->desc().usage, TextureUsage::Sampled)) return;
        TextureSubresourceRange range;
        range.firstMip = view.mipLevel;
        range.mipCount = 1;
        range.firstLayer = view.layer;
        range.layerCount = 1;
        if (!transitionTexture(*texture, TextureAccess::ShaderSample, range)) {
            throw std::runtime_error("Vulkan attachment could not transition to shader access.");
        }
    };
    for (const auto& color : s.activeFramebuffer->colorAttachments) readAfterWrite(color.texture, color.subresource);
    const auto& depth = s.activeFramebuffer->depthStencilAttachment;
    readAfterWrite(depth.texture, depth.subresource);
    s.activeFramebuffer = nullptr;
    s.active = nullptr;
}

void VulkanRenderContext::setDepthStencilState(const DepthStencilState& depth) { state_->depth = depth; }
void VulkanRenderContext::bindPipeline(GraphicsPipeline& pipeline) { state_->pipeline = pipeline; }
bool VulkanRenderContext::checkErrors(const char*) {
    return validationErrors() == state_->frameValidationErrorBaseline;
}

bool VulkanRenderContext::State::supportsVertexLayout(const VertexLayout& layout) const {
    if (!device || layout.attributes.size() > vertexLocationLimit || layout.strideBytes > vertexStrideLimit)
        return false;
    for (const auto& attribute : layout.attributes) {
        const auto format = attributeFormat(attribute.format, attribute.components);
        if (format == VK_FORMAT_UNDEFINED || attribute.location >= vertexLocationLimit ||
            attribute.offsetBytes > vertexOffsetLimit) {
            Logger::Error("Vulkan geometry creation rejected an invalid vertex attribute.");
            return false;
        }
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(physical, format, &properties);
        if (!(properties.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT)) {
            Logger::Error("Vulkan device does not support the requested vertex buffer format.");
            return false;
        }
    }
    return true;
}

std::unique_ptr<Geometry> VulkanRenderContext::createGeometry(const GeometryDesc& desc,
    const void* vertices, const void* indices) {
    auto& s = *state_;
    const auto stride = desc.layout.strideBytes;
    const auto maxBytes = (std::numeric_limits<std::size_t>::max)();
    if (!vertices || !desc.vertexCount || !s.supportsVertexLayout(desc.layout) ||
        !validVertexLayout(desc.layout) || desc.vertexCount > maxBytes / stride ||
        (desc.indexCount && (!indices || desc.indexCount > maxBytes / indexSize(desc.indexType)))) {
        Logger::Error("Vulkan geometry creation rejected invalid vertex or index data.");
        return nullptr;
    }
    std::unique_ptr<State::Mesh> mesh(new State::Mesh(s));
    try {
        mesh->desc = desc;
        mesh->vertices = s.createBuffer(stride * desc.vertexCount,
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, vertices);
        if (desc.indexCount) {
            mesh->indices = std::make_shared<State::Mesh::IndexBuffer>(s, indexSize(desc.indexType) * desc.indexCount, indices);
        }
        return std::move(mesh);
    }
    catch (const std::exception& error) {
        Logger::Error(error.what());
        return nullptr;
    }
}

namespace {

// 尚未发布的顶点只有本次复制命令使用。提交失败或独立围栏完成后可立即释放。
struct PendingVertices {
    PendingVertices(VkDevice logical, VulkanBuffer buffer) : device(logical), vertices(buffer) {}
    PendingVertices(const PendingVertices&) = delete;
    PendingVertices& operator=(const PendingVertices&) = delete;

    VkDevice device;
    VulkanBuffer vertices;
    VkFence fence = VK_NULL_HANDLE;

    ~PendingVertices() {
        if (fence) vkDestroyFence(device, fence, nullptr);
        releaseBuffer(device, vertices);
    }
};

void copyUnchangedVertices(VkCommandBuffer command, VkBuffer source, VkBuffer destination,
    const std::vector<VkBufferCopy>& regions) {
    vkCmdCopyBuffer(command, source, destination, static_cast<std::uint32_t>(regions.size()), regions.data());
    // 复制得到的新版本既能直接绘制，也可能作为下一次局部修改的来源。
    VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT | VK_PIPELINE_STAGE_2_COPY_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = destination;
    barrier.size = VK_WHOLE_SIZE;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.bufferMemoryBarrierCount = 1;
    dependency.pBufferMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(command, &dependency);
}

} // 匿名命名空间结束

std::unique_ptr<Geometry> VulkanRenderContext::cloneGeometry(const Geometry& source, const VertexLayout& layout,
    const std::vector<VertexPatch>& patches) try {
    auto& s = *state_;
    const auto* original = dynamic_cast<const State::Mesh*>(&source);
    if (!original || &original->owner != &s || !s.supportsVertexLayout(layout) ||
        !validVertexPatches(original->desc, layout, patches)) return {};

    auto mesh = std::make_unique<State::Mesh>(s);
    mesh->desc = original->desc;
    mesh->desc.layout = layout;
    mesh->indices = original->indices;
    const auto stride = layout.strideBytes;
    const auto bytes = stride * mesh->desc.vertexCount;
    std::vector<VkBufferCopy> regions;
    std::size_t cursor = 0;
    for (const auto& patch : patches) {
        const auto begin = stride * patch.firstVertex;
        if (cursor < begin) regions.push_back({cursor, cursor, begin - cursor});
        cursor = begin + stride * patch.vertexCount;
    }
    if (cursor < bytes) regions.push_back({cursor, cursor, bytes - cursor});

    // 直接映射新缓冲的一致性内存，仅写补丁。其余字节由设备复制，两个写入区域互不重叠。
    PendingVertices pending{s.device, s.createBuffer(bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, nullptr)};
    void* mapped = nullptr;
    requireVulkan(vkMapMemory(s.device, pending.vertices.memory, 0, bytes, 0, &mapped), "Map Vulkan vertex patches");
    for (const auto& patch : patches) {
        auto* begin = static_cast<unsigned char*>(mapped) + stride * patch.firstVertex;
        std::memcpy(begin, patch.data, stride * patch.vertexCount);
    }
    vkUnmapMemory(s.device, pending.vertices.memory);

    if (!regions.empty()) {
        VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkFence fence = VK_NULL_HANDLE;
        requireVulkan(vkCreateFence(s.device, &info, nullptr, &fence), "Create Vulkan geometry copy fence");
        pending.fence = fence;
        s.submitUpload([&](VkCommandBuffer command) {
            copyUnchangedVertices(command, original->vertices.buffer, pending.vertices.buffer, regions);
        }, fence);
    }
    mesh->vertices = pending.vertices;
    pending.vertices = {};
    return mesh;
} catch (const std::exception& error) {
    Logger::Error(std::string("Vulkan geometry clone failed. reason=") + error.what());
    return {};
}

NAMESPACE_END
