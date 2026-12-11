#include "VulkanInternal.h"

#if defined(RENDER_ENGINE_WITH_XESS)
#include <Base/Logger.h>
#include <xess/xess_vk.h>
#include <algorithm>
#include <cstring>
#include <windows.h>
#endif

NAMESPACE_START

#if defined(RENDER_ENGINE_WITH_XESS)
class VulkanXessLibrary {
public:
    ~VulkanXessLibrary() { if (module_) FreeLibrary(module_); }

    bool load() {
        module_ = LoadLibraryExW(L"libxess.dll", nullptr,
            LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module_) return false;
        decltype(&xessGetVersion) getVersion = nullptr;
        if (!bind(getVersion, "xessGetVersion") || !bind(instanceExtensions, "xessVKGetRequiredInstanceExtensions") ||
            !bind(deviceExtensions, "xessVKGetRequiredDeviceExtensions") || !bind(features, "xessVKGetRequiredDeviceFeatures") ||
            !bind(create, "xessVKCreateContext") || !bind(getInputRange, "xessGetOptimalInputResolution") ||
            !bind(initialize, "xessVKInit") || !bind(setVelocityScale, "xessSetVelocityScale") ||
            !bind(execute, "xessVKExecute") || !bind(destroy, "xessDestroyContext")) return false;
        xess_version_t version{};
        return getVersion(&version) == XESS_RESULT_SUCCESS && version.major == 2 && version.minor == 0 && version.patch == 2;
    }

    decltype(&xessVKGetRequiredInstanceExtensions) instanceExtensions = nullptr;
    decltype(&xessVKGetRequiredDeviceExtensions) deviceExtensions = nullptr;
    decltype(&xessVKGetRequiredDeviceFeatures) features = nullptr;
    decltype(&xessVKCreateContext) create = nullptr;
    decltype(&xessGetOptimalInputResolution) getInputRange = nullptr;
    decltype(&xessVKInit) initialize = nullptr;
    decltype(&xessSetVelocityScale) setVelocityScale = nullptr;
    decltype(&xessVKExecute) execute = nullptr;
    decltype(&xessDestroyContext) destroy = nullptr;

private:
    template<class Function>
    bool bind(Function& function, const char* name) {
        function = reinterpret_cast<Function>(GetProcAddress(module_, name));
        return function != nullptr;
    }
    HMODULE module_ = nullptr;
};

namespace {
void appendExtensions(std::vector<const char*>& extensions, const char* const* names, std::uint32_t count) {
    for (std::uint32_t i = 0; i < count; ++i) {
        if (std::none_of(extensions.begin(), extensions.end(), [&](const char* present) {
            return std::strcmp(present, names[i]) == 0;
        })) extensions.push_back(names[i]);
    }
}

bool isWithin(xess_2d_t size, xess_2d_t minimum, xess_2d_t maximum) {
    return size.x >= minimum.x && size.y >= minimum.y && size.x <= maximum.x && size.y <= maximum.y;
}

UpscalerAvailability requirementFailure(xess_result_t result) {
    return result == XESS_RESULT_ERROR_UNSUPPORTED_DEVICE ? UpscalerAvailability::DeviceUnsupported :
        UpscalerAvailability::DeviceRequirementsUnavailable;
}
}

class VulkanRenderContext::XessUpscaler final : public ExternalUpscaler {
public:
    explicit XessUpscaler(State& state) : state_(state) {}
    ~XessUpscaler() override { release(); }

    TextureFormat outputFormat(TextureFormat sceneFormat) const override { return sceneFormat; }
    TextureAccess outputAccess() const override { return TextureAccess::StorageOverwrite; }
    ReactiveMaskGrid reactiveMaskGrid() const override { return ReactiveMaskGrid::StableScene; }

    ExternalUpscaleResult dispatch(const ExternalUpscaleDispatch& input) override {
        if (!state_.recording || state_.rendering) return ExternalUpscaleResult::InputsUnavailable;
        xess_vk_execute_params_t desc{};
        desc.colorTexture = resource(input.color, false);
        desc.depthTexture = resource(input.depth, false);
        desc.velocityTexture = resource(input.motion, false);
        desc.outputTexture = resource(input.output, true);
        if (!desc.colorTexture.image || !desc.depthTexture.image || !desc.velocityTexture.image || !desc.outputTexture.image)
            return ExternalUpscaleResult::InputsUnavailable;
        const xess_2d_t scene{desc.colorTexture.width, desc.colorTexture.height};
        const xess_2d_t display{desc.outputTexture.width, desc.outputTexture.height};
        if (desc.depthTexture.width != scene.x || desc.depthTexture.height != scene.y ||
            desc.depthTexture.subresourceRange.aspectMask != VK_IMAGE_ASPECT_DEPTH_BIT ||
            desc.velocityTexture.width != scene.x || desc.velocityTexture.height != scene.y ||
            desc.velocityTexture.format != VK_FORMAT_R16G16_SFLOAT || desc.outputTexture.format != desc.colorTexture.format)
            return ExternalUpscaleResult::InputsUnavailable;
        const bool responsive = input.reactive != nullptr;
        if (responsive) {
            desc.responsivePixelMaskTexture = resource(*input.reactive, false);
            const auto& mask = desc.responsivePixelMaskTexture;
            if (!mask.image || mask.width != scene.x || mask.height != scene.y) return ExternalUpscaleResult::InputsUnavailable;
        }
        const bool recreate = !context_ || display.x != display_.x || display.y != display_.y ||
            !isWithin(scene, minimum_, maximum_) || responsive != responsive_;
        if (recreate) {
            const auto result = create(scene, display, responsive);
            if (result != ExternalUpscaleResult::Success) return result;
        }

        // XeSS Vulkan 的 X 抖动沿纹理列，Y 抖动沿 NDC 的反向。速度从当前 UV 指向前帧，
        // 缩放后使用场景纹理的像素坐标。
        desc.jitterOffsetX = input.jitterPixels.x;
        desc.jitterOffsetY = -input.jitterPixels.y;
        desc.exposureScale = input.preExposure;
        desc.inputWidth = scene.x;
        desc.inputHeight = scene.y;
        desc.resetHistory = input.reset || recreate;
        auto code = state_.xess->setVelocityScale(context_, -float(scene.x), -float(scene.y));
        if (code == XESS_RESULT_SUCCESS) code = state_.xess->execute(context_, state_.frame, &desc);
        if (code == XESS_RESULT_SUCCESS) return ExternalUpscaleResult::Success;
        Logger::Warn("XeSS Vulkan dispatch failed. code=" + std::to_string(code));
        release();
        return ExternalUpscaleResult::DispatchFailed;
    }

private:
    xess_vk_image_view_info resource(const Texture2D& texture, bool output) const {
        const auto* native = dynamic_cast<const State::Texture*>(&texture);
        const auto& desc = texture.desc();
        const auto layout = output ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (!native || &native->owner != &state_ || !native->sampledView || desc.kind != TextureKind::TwoD ||
            desc.samples != 1 || native->layouts.size() != 1 || native->layouts.front() != layout) return {};
        if (output && (native->storageAccesses.size() != 1 || native->storageAccesses.front() != outputAccess())) return {};
        auto aspects = native->aspects() & ~VK_IMAGE_ASPECT_STENCIL_BIT;
        return {native->sampledView, native->image, {aspects, 0, 1, 0, 1}, native->format, desc.width, desc.height};
    }

    ExternalUpscaleResult create(xess_2d_t scene, xess_2d_t display, bool responsive) {
        release();
        xess_context_handle_t context = nullptr;
        auto code = state_.xess->create(state_.instance, state_.physical, state_.device, &context);
        if (code != XESS_RESULT_SUCCESS) {
            Logger::Warn("XeSS Vulkan context creation failed. code=" + std::to_string(code));
            return ExternalUpscaleResult::InitializationFailed;
        }
        context_ = context;
        // 选 SDK 报告的可用区间中最高的质量档。后续动态尺寸仍在区间内时复用该上下文。
        constexpr xess_quality_settings_t presets[]{
            XESS_QUALITY_SETTING_ULTRA_QUALITY_PLUS, XESS_QUALITY_SETTING_ULTRA_QUALITY, XESS_QUALITY_SETTING_QUALITY,
            XESS_QUALITY_SETTING_BALANCED, XESS_QUALITY_SETTING_PERFORMANCE, XESS_QUALITY_SETTING_ULTRA_PERFORMANCE
        };
        for (auto preset : presets) {
            xess_2d_t optimal{}, minimum{}, maximum{};
            if (state_.xess->getInputRange(context_, &display, preset, &optimal, &minimum, &maximum) != XESS_RESULT_SUCCESS ||
                !isWithin(scene, minimum, maximum)) continue;
            xess_vk_init_params_t params{};
            params.outputResolution = display;
            params.qualitySetting = preset;
            if (responsive) params.initFlags = XESS_INIT_FLAG_RESPONSIVE_PIXEL_MASK;
            code = state_.xess->initialize(context_, &params);
            if (code != XESS_RESULT_SUCCESS) {
                Logger::Warn("XeSS Vulkan initialization failed. code=" + std::to_string(code));
                release();
                return ExternalUpscaleResult::InitializationFailed;
            }
            display_ = display;
            minimum_ = minimum;
            maximum_ = maximum;
            responsive_ = responsive;
            Logger::Info("XeSS Vulkan SR 2.0.2 initialized. preset=" + std::to_string(preset) +
                ", input range=" + std::to_string(minimum.x) + "x" + std::to_string(minimum.y) +
                ".." + std::to_string(maximum.x) + "x" + std::to_string(maximum.y));
            return ExternalUpscaleResult::Success;
        }
        release();
        return ExternalUpscaleResult::InputsUnavailable;
    }

    void release() {
        if (!context_) return;
        state_.defer([library = state_.xess, context = context_] { library->destroy(context); });
        context_ = nullptr;
    }

    State& state_;
    xess_context_handle_t context_ = nullptr;
    xess_2d_t display_{};
    xess_2d_t minimum_{};
    xess_2d_t maximum_{};
    bool responsive_ = false;
};
#endif

void VulkanRenderContext::State::loadXess(std::vector<const char*>& extensions) {
#if defined(RENDER_ENGINE_WITH_XESS)
    xessAvailability = UpscalerAvailability::RuntimeUnavailable;
    auto library = std::make_shared<VulkanXessLibrary>();
    if (!library->load()) return;
    std::uint32_t count = 0, minimumVersion = 0;
    const char* const* required = nullptr;
    const auto code = library->instanceExtensions(&count, &required, &minimumVersion);
    if (code != XESS_RESULT_SUCCESS || minimumVersion > VK_API_VERSION_1_3) {
        xessAvailability = requirementFailure(code);
        Logger::Warn("XeSS Vulkan instance requirements unavailable. code=" + std::to_string(code));
        return;
    }
    appendExtensions(extensions, required, count);
    xess = std::move(library);
#endif
}

bool VulkanRenderContext::State::enableXessRequirements(std::vector<const char*>& extensions, void*& featureChain, bool computeQueue) {
#if defined(RENDER_ENGINE_WITH_XESS)
    if (!xess) return false;
    xessAvailability = UpscalerAvailability::DeviceRequirementsUnavailable;
    if (!computeQueue) return false;
    std::uint32_t count = 0;
    const char* const* required = nullptr;
    auto code = xess->deviceExtensions(instance, physical, &count, &required);
    if (code == XESS_RESULT_SUCCESS) code = xess->features(instance, physical, &featureChain);
    if (code != XESS_RESULT_SUCCESS) {
        xessAvailability = requirementFailure(code);
        Logger::Warn("XeSS Vulkan device requirements unavailable. code=" + std::to_string(code));
        return false;
    }
    appendExtensions(extensions, required, count);
    xessAvailability = UpscalerAvailability::Available;
    return true;
#else
    return false;
#endif
}

std::unique_ptr<ExternalUpscaler> VulkanRenderContext::createXessUpscaler() {
#if defined(RENDER_ENGINE_WITH_XESS)
    if (state_->xessAvailability == UpscalerAvailability::Available) return std::make_unique<XessUpscaler>(*state_);
#endif
    return {};
}

NAMESPACE_END
