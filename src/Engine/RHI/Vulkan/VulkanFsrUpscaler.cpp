#include "VulkanInternal.h"

#if defined(RENDER_ENGINE_WITH_FSR)
#include <Base/Logger.h>
#include <ffx_api/ffx_upscale.h>
#include <ffx_api/vk/ffx_api_vk.h>
#include <algorithm>
#include <cstring>
#include <windows.h>
#endif

NAMESPACE_START

#if defined(RENDER_ENGINE_WITH_FSR)
class VulkanFsrLibrary {
public:
    ~VulkanFsrLibrary() { if (module) FreeLibrary(module); }

    bool load() {
        module = LoadLibraryExW(L"render_engine_fidelityfx_vk.dll", nullptr,
            LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) return false;
        create = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(module, "ffxCreateContext"));
        destroy = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(module, "ffxDestroyContext"));
        query = reinterpret_cast<PfnFfxQuery>(GetProcAddress(module, "ffxQuery"));
        dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(module, "ffxDispatch"));
        if (!create || !destroy || !query || !dispatch) return false;

        ffxQueryDescGetVersions providers{};
        providers.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
        providers.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
        std::uint64_t count = 0;
        providers.outputCount = &count;
        if (query(nullptr, &providers.header) != FFX_API_RETURN_OK || !count) return false;
        std::vector<std::uint64_t> ids(count);
        std::vector<const char*> names(count);
        providers.versionIds = ids.data();
        providers.versionNames = names.data();
        if (query(nullptr, &providers.header) != FFX_API_RETURN_OK) return false;
        for (std::size_t i = 0; i < count; ++i) {
            if (names[i] && std::strcmp(names[i], "3.1.4") == 0) {
                versionId = ids[i];
                return true;
            }
        }
        return false;
    }

    HMODULE module = nullptr;
    PfnFfxCreateContext create = nullptr;
    PfnFfxDestroyContext destroy = nullptr;
    PfnFfxQuery query = nullptr;
    PfnFfxDispatch dispatch = nullptr;
    std::uint64_t versionId = 0;
};

namespace {
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL fsrDeviceProc(VkDevice device, const char* name) {
    // 1.1.4 根据物理扩展列表调用旧符号。此函数已提升为核心 Vulkan。
    if (std::strcmp(name, "vkGetBufferMemoryRequirements2KHR") == 0) name = "vkGetBufferMemoryRequirements2";
    return vkGetDeviceProcAddr(device, name);
}

FfxApiDimensions2D extentOf(const Texture2D& texture) {
    return {texture.desc().width, texture.desc().height};
}

bool sameExtent(FfxApiDimensions2D left, FfxApiDimensions2D right) {
    return left.width == right.width && left.height == right.height;
}

FfxApiResource imageResource(VkImage image, const TextureDesc& texture, VkFormat format, bool output) {
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {texture.width, texture.height, 1};
    info.arrayLayers = 1;
    info.mipLevels = 1;
    info.usage = output ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_SAMPLED_BIT;
    auto description = ffxApiGetImageResourceDescriptionVK(image, info, 0);
    return ffxApiGetResourceVK(image, description,
        output ? FFX_API_RESOURCE_STATE_UNORDERED_ACCESS : FFX_API_RESOURCE_STATE_COMPUTE_READ);
}
}

class VulkanRenderContext::FsrUpscaler final : public ExternalUpscaler {
public:
    explicit FsrUpscaler(State& state) : state_(state) {}
    ~FsrUpscaler() override { release(); }

    ExternalUpscaleResult dispatch(const ExternalUpscaleDispatch& input) override {
        if (!state_.recording || state_.rendering) return ExternalUpscaleResult::InputsUnavailable;
        const auto scene = extentOf(input.color);
        const auto display = extentOf(input.output);
        const auto color = resource(input.color, scene, false);
        const auto depth = resource(input.depth, scene, false);
        const auto motion = resource(input.motion, scene, false);
        const auto reactive = input.reactive ? resource(*input.reactive, scene, false) : FfxApiResource{};
        const auto output = resource(input.output, display, true);
        if (!color.resource || !depth.resource || !motion.resource || !output.resource ||
            (input.reactive && !reactive.resource) || scene.width > display.width || scene.height > display.height) {
            return ExternalUpscaleResult::InputsUnavailable;
        }
        const bool needsContext = !context_ || !sameExtent(display_, display);
        if (needsContext && !create(display)) return ExternalUpscaleResult::InitializationFailed;

        ffxDispatchDescUpscale desc{};
        desc.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
        desc.commandList = state_.frame;
        desc.color = color;
        desc.depth = depth;
        desc.motionVectors = motion;
        desc.reactive = reactive;
        desc.output = output;
        // Vulkan 场景图像的纹理行与引擎 UV 同向。FSR 重投影使用当前到前帧的像素位移。
        desc.motionVectorScale = {-float(scene.width), -float(scene.height)};
        desc.jitterOffset = {input.jitterPixels.x, input.jitterPixels.y};
        desc.renderSize = scene;
        desc.upscaleSize = display;
        desc.preExposure = input.preExposure;
        desc.frameTimeDelta = static_cast<float>(std::clamp(input.deltaSeconds * 1000.0, 0.0, 1000.0));
        desc.reset = input.reset || needsContext;
        desc.cameraNear = input.nearPlane;
        desc.cameraFar = input.farPlane;
        desc.cameraFovAngleVertical = input.verticalFovRadians;
        desc.viewSpaceToMetersFactor = 1.f;
        const auto code = state_.fsr->dispatch(&context_, &desc.header);
        if (code == FFX_API_RETURN_OK) return ExternalUpscaleResult::Success;
        Logger::Warn("FidelityFX Vulkan upscale dispatch failed. code=" + std::to_string(code));
        release();
        return ExternalUpscaleResult::DispatchFailed;
    }

private:
    FfxApiResource resource(const Texture2D& texture, FfxApiDimensions2D extent, bool output) const {
        const auto* native = dynamic_cast<const State::Texture*>(&texture);
        const auto& desc = texture.desc();
        const auto layout = output ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        const auto usage = output ? TextureUsage::Storage : TextureUsage::Sampled;
        if (!native || &native->owner != &state_ || !sameExtent(extentOf(texture), extent) ||
            desc.kind != TextureKind::TwoD || desc.samples != 1 || !hasUsage(desc.usage, usage) ||
            native->layouts.size() != 1 || native->layouts.front() != layout) return {};
        auto sdkImage = imageResource(native->image, desc, native->format, output);
        if (sdkImage.description.format == FFX_API_SURFACE_FORMAT_UNKNOWN) return {};
        return sdkImage;
    }

    bool create(FfxApiDimensions2D display) {
        release();
        ffxCreateBackendVKDesc backend{};
        backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
        backend.vkDevice = state_.device;
        backend.vkPhysicalDevice = state_.physical;
        backend.vkDeviceProcAddr = fsrDeviceProc;
        ffxOverrideVersion versionOverride{};
        versionOverride.header = {FFX_API_DESC_TYPE_OVERRIDE_VERSION, &backend.header};
        versionOverride.versionId = state_.fsr->versionId;
        ffxCreateContextDescUpscale desc{};
        desc.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, &versionOverride.header};
        desc.flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION |
            FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
        // 预留等于显示网格的输入上限，动态切档时无需重建 SDK 资源。
        desc.maxRenderSize = display;
        desc.maxUpscaleSize = display;
        const auto code = state_.fsr->create(&context_, &desc.header, nullptr);
        if (code != FFX_API_RETURN_OK) {
            Logger::Warn("FidelityFX Vulkan upscale initialization failed. code=" + std::to_string(code));
            context_ = nullptr;
            return false;
        }
        display_ = display;
        ffxQueryGetProviderVersion version{};
        version.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
        if (state_.fsr->query(&context_, &version.header) == FFX_API_RETURN_OK && version.versionName)
            Logger::Info(std::string("FidelityFX Vulkan upscale provider: ") + version.versionName);
        return true;
    }

    void release() {
        if (!context_) return;
        // 已录制的 SDK 命令仍可能引用私有历史和管线。沿用帧 fence 延迟回收。
        state_.defer([library = state_.fsr, context = context_]() mutable { library->destroy(&context, nullptr); });
        context_ = nullptr;
    }

    State& state_;
    ffxContext context_ = nullptr;
    FfxApiDimensions2D display_{};
};
#endif

void VulkanRenderContext::State::loadFsr() {
#if defined(RENDER_ENGINE_WITH_FSR)
    fsrAvailability = UpscalerAvailability::RuntimeUnavailable;
    auto library = std::make_shared<VulkanFsrLibrary>();
    if (library->load()) fsr = std::move(library);
#endif
}

void VulkanRenderContext::State::enableFsrFeatures(VkPhysicalDeviceFeatures& enabled,
    VkPhysicalDeviceVulkan12Features& vulkan12, VkPhysicalDeviceVulkan13Features& vulkan13, bool computeQueue) {
#if defined(RENDER_ENGINE_WITH_FSR)
    if (!fsr) return;
    fsrAvailability = UpscalerAvailability::DeviceUnsupported;
    if (!computeQueue) return;
    VkPhysicalDeviceVulkan12Features available12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features available13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceFeatures2 available{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    available.pNext = &available12;
    available12.pNext = &available13;
    vkGetPhysicalDeviceFeatures2(physical, &available);
    if (!available.features.shaderStorageImageExtendedFormats || !available.features.shaderStorageImageWriteWithoutFormat ||
        !available12.separateDepthStencilLayouts || (available12.shaderFloat16 && !available.features.shaderInt16))
        return;
    constexpr VkSubgroupFeatureFlags required = VK_SUBGROUP_FEATURE_BASIC_BIT |
        VK_SUBGROUP_FEATURE_ARITHMETIC_BIT | VK_SUBGROUP_FEATURE_QUAD_BIT;
    VkPhysicalDeviceSubgroupProperties subgroup{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties.pNext = &subgroup;
    vkGetPhysicalDeviceProperties2(physical, &properties);
    if ((subgroup.supportedOperations & required) != required || !(subgroup.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT))
        return;
    enabled.shaderStorageImageExtendedFormats = VK_TRUE;
    enabled.shaderStorageImageWriteWithoutFormat = VK_TRUE;
    enabled.shaderInt16 = available.features.shaderInt16;
    // SDK 以物理设备报告选择 FP16 和子组变体；将用于选择的逻辑设备功能同时打开。
    vulkan12.shaderFloat16 = available12.shaderFloat16;
    // SDK 对打包的场景深度只同步深度 aspect，模板内容仍由 RHI 管理。
    vulkan12.separateDepthStencilLayouts = VK_TRUE;
    vulkan13.subgroupSizeControl = available13.subgroupSizeControl;
    vulkan13.computeFullSubgroups = available13.computeFullSubgroups;
    vulkan13.pNext = &vulkan12;
    fsrAvailability = UpscalerAvailability::Available;
#endif
}

UpscalerAvailability VulkanRenderContext::externalUpscalerAvailability(ExternalUpscalerKind kind) const {
    return kind == ExternalUpscalerKind::Fsr ? state_->fsrAvailability : UpscalerAvailability::SdkUnavailable;
}

std::unique_ptr<ExternalUpscaler> VulkanRenderContext::createExternalUpscaler(ExternalUpscalerKind kind) {
#if defined(RENDER_ENGINE_WITH_FSR)
    if (kind == ExternalUpscalerKind::Fsr && externalUpscalerAvailability(kind) == UpscalerAvailability::Available) {
        return std::make_unique<FsrUpscaler>(*state_);
    }
#endif
    return {};
}

NAMESPACE_END
