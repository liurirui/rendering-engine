#pragma once

#include <Base/Constants.h>
#include <glm/glm.hpp>
#include <memory>
#include <vector>

NAMESPACE_START

class Texture2D;

enum class BillboardAlignment { Camera, Upright, Velocity, Horizontal };
enum class BillboardBlend { Alpha, Additive };

// 世界坐标，尺寸是完整宽高，旋转为弧度。颜色为未预乘的线性 HDR。
struct Billboard {
    glm::vec3 center{};
    float rotation = 0.f;
    glm::vec3 velocity{};
    float softness = 0.f; // 与不透明表面的淡出距离，世界单位。
    glm::vec2 size{1.f};
    BillboardAlignment alignment = BillboardAlignment::Camera;
    BillboardBlend blend = BillboardBlend::Alpha;
    glm::vec4 color{1.f};
    glm::vec4 uvRect{0.f, 0.f, 1.f, 1.f}; // 图集的左下角和宽高。
    std::shared_ptr<Texture2D> atlas; // 空纹理使用解析柔边圆斑。
    bool precipitation = false; // 仅降水使用露天遮挡，室内发射器不受影响。
};

using Billboards = std::vector<Billboard>;

NAMESPACE_END
