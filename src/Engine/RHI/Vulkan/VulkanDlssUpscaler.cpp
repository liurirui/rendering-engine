#include "VulkanInternal.h"

#if defined(RENDER_ENGINE_WITH_DLSS)
#include <Base/Logger.h>
#include <nvsdk_ngx_helpers.h>
#include <nvsdk_ngx_helpers_vk.h>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <windows.h>
#endif

NAMESPACE_START

#if defined(RENDER_ENGINE_WITH_DLSS)
namespace {
// 为引擎自身使用的 NGX 项目标识。发现、初始化共用同一值。
constexpr char projectId[] = "b31e02ba-b83d-47c9-a2dc-86e5adcaba30";
constexpr char engineVersion[] = "1.0";

std::filesystem::path executableDirectory() {
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return {};
    path.resize(length);
    return std::filesystem::path(path).parent_path();
}

bool appendRequiredExtensions(std::vector<const char*>& enabled, const std::vector<VkExtensionProperties>& required,
    const std::vector<VkExtensionProperties>& available) {
    for (const auto& request : required) {
        if (std::none_of(available.begin(), available.end(), [&](const auto& extension) {
            return std::strcmp(request.extensionName, extension.extensionName) == 0;
        })) {
            Logger::Warn(std::string("DLSS Vulkan extension unavailable: ") + request.extensionName);
            return false;
        }
    }
    for (const auto& request : required) {
        if (std::none_of(enabled.begin(), enabled.end(), [&](const char* name) {
            return std::strcmp(request.extensionName, name) == 0;
        })) enabled.push_back(request.extensionName);
    }
    return true;
}

bool fits(VkExtent2D size, VkExtent2D minimum, VkExtent2D maximum) {
    return size.width >= minimum.width && size.height >= minimum.height &&
        size.width <= maximum.width && size.height <= maximum.height;
}
}

class VulkanDlssRuntime {
public:
    NVSDK_NGX_FeatureDiscoveryInfo discovery() const {
        NVSDK_NGX_FeatureDiscoveryInfo info{};
        info.SDKVersion = NVSDK_NGX_Version_API;
        info.FeatureID = NVSDK_NGX_Feature_SuperSampling;
        info.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Project_Id;
        info.Identifier.v.ProjectDesc = {projectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, engineVersion};
        info.ApplicationDataPath = dataPath.c_str();
        return info;
    }

    std::wstring dataPath;
    std::vector<VkExtensionProperties> instanceRequirements;
    std::vector<VkExtensionProperties> deviceRequirements;
    bool initialized = false;
};

class VulkanRenderContext::DlssUpscaler final : public ExternalUpscaler {
public:
    explicit DlssUpscaler(State& state) : state_(state) {}
    ~DlssUpscaler() override { release(); }

    // NGX 可在 GENERAL 布局中用 Vulkan 传输命令清除输出。
    TextureAccess outputAccess() const override { return TextureAccess::StorageOverwriteWithClear; }
    TextureUsage outputUsage() const override { return ExternalUpscaler::outputUsage() | TextureUsage::TransferDestination; }

    ExternalUpscaleResult dispatch(const ExternalUpscaleDispatch& input) override {
        if (!state_.recording || state_.rendering) return ExternalUpscaleResult::InputsUnavailable;
        const auto* color = image(input.color, false);
        const auto* depth = image(input.depth, false);
        const auto* motion = image(input.motion, false);
        const auto* output = image(input.output, true);
        if (!color || !depth || !motion || !output || !(depth->aspects() & VK_IMAGE_ASPECT_DEPTH_BIT) ||
            motion->format != VK_FORMAT_R16G16_SFLOAT ||
            depth->width() != color->width() || depth->height() != color->height() ||
            motion->width() != color->width() || motion->height() != color->height()) {
            return ExternalUpscaleResult::InputsUnavailable;
        }

        const VkExtent2D scene{color->width(), color->height()};
        const VkExtent2D display{output->width(), output->height()};
        const bool recreate = !feature_ || display.width != display_.width || display.height != display_.height ||
            !fits(scene, minimum_, maximum_);
        if (recreate) {
            const auto result = create(scene, display);
            if (result != ExternalUpscaleResult::Success) return result;
        }

        auto colorResource = resource(*color, false);
        auto depthResource = resource(*depth, false);
        auto motionResource = resource(*motion, false);
        auto outputResource = resource(*output, true);
        NVSDK_NGX_VK_DLSS_Eval_Params desc{};
        desc.Feature.pInColor = &colorResource;
        desc.Feature.pInOutput = &outputResource;
        desc.pInDepth = &depthResource;
        desc.pInMotionVectors = &motionResource;
        desc.InRenderSubrectDimensions = {scene.width, scene.height};
        // Vulkan 的纹素行顺序决定纵轴。DLSS 接收当前到前帧的位移与同坐标系的投影抖动。
        desc.InMVScaleX = -float(scene.width);
        desc.InMVScaleY = -float(scene.height);
        desc.InJitterOffsetX = input.jitterPixels.x;
        desc.InJitterOffsetY = input.jitterPixels.y;
        desc.InPreExposure = input.preExposure;
        desc.InExposureScale = 1.f;
        desc.InFrameTimeDeltaInMsec = static_cast<float>(input.deltaSeconds * 1000.0);
        desc.InReset = input.reset || recreate;
        const auto code = NGX_VULKAN_EVALUATE_DLSS_EXT(state_.frame, feature_, parameters_, &desc);
        if (NVSDK_NGX_SUCCEED(code)) return ExternalUpscaleResult::Success;
        Logger::Warn("DLSS Vulkan evaluation failed. code=" + std::to_string(code));
        release();
        return ExternalUpscaleResult::DispatchFailed;
    }

private:
    const State::Texture* image(const Texture2D& texture, bool output) const {
        const auto* native = dynamic_cast<const State::Texture*>(&texture);
        const auto layout = output ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (!native || &native->owner != &state_ || !native->sampledView || texture.desc().kind != TextureKind::TwoD ||
            texture.desc().samples != 1 || native->layouts.size() != 1 || native->layouts.front() != layout ||
            (output && (native->storageAccesses.size() != 1 || native->storageAccesses.front() != outputAccess()))) return nullptr;
        return native;
    }

    static NVSDK_NGX_Resource_VK resource(const State::Texture& texture, bool output) {
        const VkImageSubresourceRange range{texture.aspects() & ~VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
        return NVSDK_NGX_Create_ImageView_Resource_VK(texture.sampledView, texture.image, range, texture.format,
            texture.width(), texture.height(), output);
    }

    ExternalUpscaleResult create(VkExtent2D scene, VkExtent2D display) {
        release();
        auto code = NVSDK_NGX_VULKAN_GetCapabilityParameters(&parameters_);
        if (NVSDK_NGX_FAILED(code) || !parameters_) {
            Logger::Warn("DLSS Vulkan parameters unavailable. code=" + std::to_string(code));
            release();
            return ExternalUpscaleResult::InitializationFailed;
        }
        constexpr NVSDK_NGX_PerfQuality_Value presets[]{NVSDK_NGX_PerfQuality_Value_MaxQuality,
            NVSDK_NGX_PerfQuality_Value_Balanced, NVSDK_NGX_PerfQuality_Value_MaxPerf, NVSDK_NGX_PerfQuality_Value_UltraPerformance};
        for (auto preset : presets) {
            VkExtent2D optimum{}, minimum{}, maximum{};
            float sharpness = 0.f;
            code = NGX_DLSS_GET_OPTIMAL_SETTINGS(parameters_, display.width, display.height, preset, &optimum.width,
                &optimum.height, &maximum.width, &maximum.height, &minimum.width, &minimum.height, &sharpness);
            if (NVSDK_NGX_FAILED(code) || !fits(scene, minimum, maximum)) continue;
            // Create 使用 SDK 给出的标称尺寸。每帧 Evaluate 另传实际的输入子矩形。
            NVSDK_NGX_DLSS_Create_Params desc{};
            desc.Feature.InWidth = optimum.width;
            desc.Feature.InHeight = optimum.height;
            desc.Feature.InTargetWidth = display.width;
            desc.Feature.InTargetHeight = display.height;
            desc.Feature.InPerfQualityValue = preset;
            desc.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
                NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
            code = NGX_VULKAN_CREATE_DLSS_EXT1(state_.device, state_.frame, 1, 1, &feature_, parameters_, &desc);
            if (NVSDK_NGX_FAILED(code) || !feature_) {
                Logger::Warn("DLSS Vulkan feature creation failed. code=" + std::to_string(code));
                release();
                return ExternalUpscaleResult::InitializationFailed;
            }
            display_ = display;
            minimum_ = minimum;
            maximum_ = maximum;
            Logger::Info("DLSS Vulkan SR feature created. preset=" + std::to_string(preset) +
                ", input range=" + std::to_string(minimum.width) + "x" + std::to_string(minimum.height) +
                ".." + std::to_string(maximum.width) + "x" + std::to_string(maximum.height));
            return ExternalUpscaleResult::Success;
        }
        release();
        return ExternalUpscaleResult::InputsUnavailable;
    }

    void release() {
        if (!feature_ && !parameters_) return;
        state_.defer([feature = feature_, parameters = parameters_] {
            if (feature) NVSDK_NGX_VULKAN_ReleaseFeature(feature);
            if (parameters) NVSDK_NGX_VULKAN_DestroyParameters(parameters);
        });
        feature_ = nullptr;
        parameters_ = nullptr;
    }

    State& state_;
    NVSDK_NGX_Handle* feature_ = nullptr;
    NVSDK_NGX_Parameter* parameters_ = nullptr;
    VkExtent2D display_{};
    VkExtent2D minimum_{};
    VkExtent2D maximum_{};
};
#endif

void VulkanRenderContext::State::loadDlss(std::vector<const char*>& extensions) {
#if defined(RENDER_ENGINE_WITH_DLSS)
    dlssAvailability = UpscalerAvailability::RuntimeUnavailable;
    std::error_code error;
    const auto executablePath = executableDirectory();
    if (executablePath.empty() || !std::filesystem::is_regular_file(executablePath / "nvngx_dlss.dll", error)) return;
    const auto dataPath = std::filesystem::absolute("logs/ngx", error);
    if (error) return;
    std::filesystem::create_directories(dataPath, error);
    if (error) return;
    auto runtime = std::make_shared<VulkanDlssRuntime>();
    runtime->dataPath = dataPath.wstring();
    const auto discovery = runtime->discovery();
    std::uint32_t count = 0;
    VkExtensionProperties* requested = nullptr;
    const auto code = NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements(&discovery, &count, &requested);
    if (NVSDK_NGX_FAILED(code)) {
        Logger::Warn("DLSS Vulkan instance discovery failed. code=" + std::to_string(code));
        return;
    }
    if (count) runtime->instanceRequirements.assign(requested, requested + count);
    requireVulkan(vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr), "Enumerate Vulkan instance extensions");
    std::vector<VkExtensionProperties> available(count);
    requireVulkan(vkEnumerateInstanceExtensionProperties(nullptr, &count, available.data()), "Read Vulkan instance extensions");
    if (!appendRequiredExtensions(extensions, runtime->instanceRequirements, available)) {
        dlssAvailability = UpscalerAvailability::DeviceRequirementsUnavailable;
        return;
    }
    dlss = std::move(runtime);
#endif
}

bool VulkanRenderContext::State::enableDlssRequirements(std::vector<const char*>& extensions,
    VkPhysicalDeviceVulkan12Features& features, bool computeQueue) {
#if defined(RENDER_ENGINE_WITH_DLSS)
    if (!dlss) return false;
    dlssAvailability = UpscalerAvailability::DeviceRequirementsUnavailable;
    if (!computeQueue) return false;
    const auto discovery = dlss->discovery();
    NVSDK_NGX_FeatureRequirement support{};
    auto code = NVSDK_NGX_VULKAN_GetFeatureRequirements(instance, physical, &discovery, &support);
    if (NVSDK_NGX_FAILED(code) || support.FeatureSupported != NVSDK_NGX_FeatureSupportResult_Supported) {
        if (NVSDK_NGX_SUCCEED(code) && (support.FeatureSupported & NVSDK_NGX_FeatureSupportResult_AdapterUnsupported))
            dlssAvailability = UpscalerAvailability::DeviceUnsupported;
        Logger::Warn("DLSS Vulkan feature requirements unavailable. code=" + std::to_string(code) +
            ", reported requirements=" + std::to_string(support.FeatureSupported));
        return false;
    }
    std::uint32_t count = 0;
    VkExtensionProperties* requested = nullptr;
    code = NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements(instance, physical, &discovery, &count, &requested);
    if (NVSDK_NGX_FAILED(code)) {
        Logger::Warn("DLSS Vulkan device extension discovery failed. code=" + std::to_string(code));
        return false;
    }
    dlss->deviceRequirements.clear();
    if (count) dlss->deviceRequirements.assign(requested, requested + count);
    VkPhysicalDeviceVulkan12Features available12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 availableFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &available12};
    vkGetPhysicalDeviceFeatures2(physical, &availableFeatures);
    if (!available12.bufferDeviceAddress) return false;
    requireVulkan(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr), "Enumerate DLSS Vulkan extensions");
    std::vector<VkExtensionProperties> available(count);
    requireVulkan(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, available.data()), "Read DLSS Vulkan extensions");
    if (!appendRequiredExtensions(extensions, dlss->deviceRequirements, available)) return false;
    features.bufferDeviceAddress = VK_TRUE;
    dlssAvailability = UpscalerAvailability::Available;
    return true;
#else
    return false;
#endif
}

void VulkanRenderContext::State::initializeDlss() {
#if defined(RENDER_ENGINE_WITH_DLSS)
    if (dlssAvailability != UpscalerAvailability::Available) return;
    const auto code = NVSDK_NGX_VULKAN_Init_with_ProjectID(projectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, engineVersion,
        dlss->dataPath.c_str(), instance, physical, device, vkGetInstanceProcAddr, vkGetDeviceProcAddr);
    if (NVSDK_NGX_FAILED(code)) {
        dlssAvailability = UpscalerAvailability::RuntimeUnavailable;
        Logger::Warn("DLSS Vulkan NGX initialization failed. code=" + std::to_string(code));
        return;
    }
    dlss->initialized = true;
    NVSDK_NGX_Parameter* parameters = nullptr;
    const auto capabilities = NVSDK_NGX_VULKAN_GetCapabilityParameters(&parameters);
    int available = 0;
    if (NVSDK_NGX_SUCCEED(capabilities) && parameters)
        NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSampling_Available, &available);
    if (parameters) NVSDK_NGX_VULKAN_DestroyParameters(parameters);
    if (!available) {
        dlssAvailability = UpscalerAvailability::RuntimeUnavailable;
        Logger::Warn("DLSS Vulkan NGX did not report Super Resolution available.");
    }
#endif
}

void VulkanRenderContext::State::shutdownDlss() {
#if defined(RENDER_ENGINE_WITH_DLSS)
    if (dlss && dlss->initialized) NVSDK_NGX_VULKAN_Shutdown1(device);
#endif
}

std::unique_ptr<ExternalUpscaler> VulkanRenderContext::createDlssUpscaler() {
#if defined(RENDER_ENGINE_WITH_DLSS)
    if (state_->dlssAvailability == UpscalerAvailability::Available) return std::make_unique<DlssUpscaler>(*state_);
#endif
    return {};
}

NAMESPACE_END
