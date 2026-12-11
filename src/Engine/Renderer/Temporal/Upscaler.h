#pragma once

#include <Renderer/RenderGraph/RenderGraphResource.h>
#include <glm/vec2.hpp>

NAMESPACE_START

inline const char* upscalerAvailabilityText(UpscalerAvailability availability) {
    switch (availability) {
    case UpscalerAvailability::Available: return "available";
    case UpscalerAvailability::BackendUnsupported: return "unsupported backend";
    case UpscalerAvailability::SdkUnavailable: return "SDK adapter unavailable in this build";
    case UpscalerAvailability::RuntimeUnavailable: return "compatible SDK runtime unavailable";
    case UpscalerAvailability::DeviceUnsupported: return "device does not support this SDK";
    case UpscalerAvailability::DeviceRequirementsUnavailable: return "SDK Vulkan requirements unavailable";
    }
    return "unknown";
}

struct TemporalUvBounds {
    glm::vec2 minUV{1.f};
    glm::vec2 maxUV{0.f};
};

// 这些句柄只在本帧 RenderGraph 中有效。所有输入在场景网格，且不含工作台 UI。
struct UpscaleFrameInput {
    RenderGraphResourceHandle hdr; // 线性 HDR，预曝光为 1。
    RenderGraphResourceHandle depth; // [0, 1] 的设备深度，背景为 1。
    RenderGraphResourceHandle motion; // 稳定 UV 的当前减前帧；乘以场景宽高得到场景像素位移。
    RenderGraphResourceHandle motionValidity;
    RenderGraphResourceHandle reactiveMask;
    glm::ivec2 sceneExtent{0};
    glm::ivec2 displayExtent{0};
    glm::vec2 jitterUV{0.f}; // 从稳定 UV 查光栅输入时加此偏移，原点在左下。
    double deltaSeconds = 0.0; // 两次连续且成功提交的场景间隔；不可用时为零。
    float displayExposure = 1.f; // 显示色调映射的曝光倍率。
    bool resetHistory = true; // 缺少可复用的反馈时重建从当前帧开始。
    TemporalUvBounds reactiveCoverage; // 当前透明区域在稳定 UV 上的保守包围范围。
};

// 有效时供后处理优先选择。候选未成功写入时，图继续使用同帧的上一项颜色。
struct UpscaleOutput {
    RenderGraphResourceHandle hdr;
    glm::ivec2 extent{0};
    RenderGraphResourceHandle fallback;
};

NAMESPACE_END
