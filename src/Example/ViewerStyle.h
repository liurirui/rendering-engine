#pragma once

struct GLFWwindow;

namespace realtimerenderingengine {

float viewerWindowScale(GLFWwindow* window);

// 只用于当前宿主的 ImGui 上下文。平台输入桥已初始化，尚未开始新一帧。
class ViewerStyle {
public:
    // 首帧由后端正常上传字体。此后仅图集重建时返回 true，要求后端替换原字体纹理。
    bool prepare(float scale);
private:
    float scale_ = 0.f;
};

}
