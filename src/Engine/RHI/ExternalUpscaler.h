#pragma once

#include <RHI/Texture2D.h>
#include <glm/vec2.hpp>

NAMESPACE_START

enum class ExternalUpscalerKind { Fsr, Dlss, Xess };
enum class UpscalerAvailability {
    Available, BackendUnsupported, SdkUnavailable, RuntimeUnavailable, DeviceUnsupported, DeviceRequirementsUnavailable
};
enum class ExternalUpscaleResult { Success, InputsUnavailable, InitializationFailed, DispatchFailed };
enum class ReactiveMaskGrid { None, StableScene, RasterScene };

// 单采样场景输入按纹理行存储，输出由调用者持有。每个实例只积累一个视图的历史。
struct ExternalUpscaleDispatch {
    const Texture2D& color;  // 线性 HDR，包含透明物体，不含界面。
    const Texture2D& depth;  // [0, 1] 的设备深度，远处为 1。
    const Texture2D& motion; // 纹理 UV 中当前减前帧，未叠加抖动。
    const Texture2D* reactive; // 可选的单通道 [0, 1] 响应遮罩。
    const Texture2D& output;
    glm::vec2 jitterPixels; // 渲染图像相对稳定纹理 UV 的位移，单位为场景像素。
    double deltaSeconds;
    float preExposure;
    float nearPlane;
    float farPlane;
    float verticalFovRadians;
    bool reset;
};

class ExternalUpscaler {
public:
    virtual ~ExternalUpscaler() = default;
    // 供帧图分配和声明输出。SDK 可以要求与输入格式一致或在本阶段读取自己的写入。
    virtual TextureFormat outputFormat(TextureFormat) const { return TextureFormat::RGBA16_Float; }
    virtual TextureAccess outputAccess() const { return TextureAccess::StorageWrite; }
    virtual TextureUsage outputUsage() const { return TextureUsage::Sampled | TextureUsage::Storage | TextureUsage::ColorAttachment; }
    // SDK 在场景网格上选择稳定或随光栅抖动的响应遮罩。
    virtual ReactiveMaskGrid reactiveMaskGrid() const { return ReactiveMaskGrid::None; }
    // 在图形作用域外录制。输入为 ShaderSample，输出状态由 outputAccess 指定，返回时恢复该状态。
    virtual ExternalUpscaleResult dispatch(const ExternalUpscaleDispatch& input) = 0;
};

NAMESPACE_END
