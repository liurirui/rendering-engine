#pragma once

#include <Assets/ShaderLibrary.h>
#include <glm/vec3.hpp>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace realtimerenderingengine {

enum class DisplayEffectStage { HdrLens, LinearDisplay };
enum class DisplayEffectResource { SceneDepth, ExposureState };

struct DisplayEffectParameter {
    std::string name;
    std::variant<float, glm::vec3> value;
};

// 全屏阶段隐含线性 screenTexture。附加采样只接受声明的当前帧资源，缺任一项时沿用前一级颜色。
// 场景深度位于内部场景分辨率，曝光状态为 1×1。注册者提供着色技术及常量，不持有图资源或设备命令。
// effectSourceExtent 和 effectDestinationExtent 为采样颜色和输出颜色的像素尺寸，由引擎提供。
// 提供程序反射中的每个业务 float 或 vec3 常量。热替换后声明不再完整时跳过该效果。
struct DisplayEffect {
    std::string id;
    DisplayEffectStage stage = DisplayEffectStage::HdrLens;
    int priority = 0;
    ShaderHandle technique;
    std::vector<DisplayEffectResource> requiredResources;
    std::vector<DisplayEffectParameter> parameters;
    bool enabled = true;
};

}
