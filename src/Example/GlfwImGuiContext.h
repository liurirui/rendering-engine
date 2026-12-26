#pragma once

struct GLFWwindow;
struct ImGuiContext;
struct ImDrawData;

namespace realtimerenderingengine {

// 宿主在窗口存活时持有 ImGui 上下文和 GLFW 输入桥。渲染后端在此上下文内自行初始化 GPU 资源。
class GlfwImGuiContext {
public:
    using PlatformInit = bool (*)(GLFWwindow*, bool);

    GlfwImGuiContext() = default;
    ~GlfwImGuiContext();
    GlfwImGuiContext(const GlfwImGuiContext&) = delete;
    GlfwImGuiContext& operator=(const GlfwImGuiContext&) = delete;

    bool initialize(GLFWwindow* window, PlatformInit initializePlatform);
    void makeCurrent() const;
    void beginFrame();
    ImDrawData* finishFrame() const;
    void shutdown();

private:
    ImGuiContext* context_ = nullptr;
    bool gamepadReady_ = false;
};

}
