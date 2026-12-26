#include "ViewerStyle.h"
#include <Editor/WorkbenchStyle.h>
#include <Engine/Base/Logger.h>
#include <imgui.h>
#include <algorithm>
#include <filesystem>
#include <stdexcept>

#ifdef _WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#endif

namespace realtimerenderingengine {
namespace {
std::filesystem::path systemFonts() {
#ifdef _WIN32
    wchar_t directory[MAX_PATH];
    const auto length = GetWindowsDirectoryW(directory, MAX_PATH);
    if (length && length < MAX_PATH) return std::filesystem::path(directory) / L"Fonts";
#endif
    return {};
}
}

float viewerWindowScale(GLFWwindow* window) {
#ifdef _WIN32
    // 本仓 GLFW 3.2 没有窗口内容缩放接口。只查询窗口当前 DPI，不更改进程感知模式。
    using DpiQuery = UINT (WINAPI*)(HWND);
    static const auto query = reinterpret_cast<DpiQuery>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    if (query) {
        const auto dpi = query(glfwGetWin32Window(window));
        if (dpi >= 96 && dpi <= 480) return float(dpi) / 96.f;
    }
#endif
    return 1.f;
}

bool ViewerStyle::prepare(float scale) {
    if (scale_ == scale) return false;
    const bool replace = scale_ != 0.f;
    applyWorkbenchStyle();
    auto& style = ImGui::GetStyle();
    style.ScaleAllSizes(scale);
    style.WindowMinSize = {1, 1};
    style.WindowBorderSize = style.PopupBorderSize = 1.f;
    auto& io = ImGui::GetIO();
    io.MouseDragThreshold = 6.f * scale;
    io.MouseDoubleClickMaxDist = 6.f * scale;
    auto& fonts = *io.Fonts;
    fonts.Clear();
    const auto directory = systemFonts();
    // 只借用系统已安装的字体，不把字体文件打进发布包。范围由图集借用，需保持静态寿命。
    static const ImWchar ranges[]{0x20, 0xff, 0x2000, 0x206f, 0x2190, 0x2193, 0x2212, 0x2212,
        0x3000, 0x303f, 0x4e00, 0x9fff, 0xff00, 0xffef, 0};
    ImFontConfig config;
    config.OversampleH = config.OversampleV = 1;
    // 超过 200% 后放大 28 像素字形，限制完整中文字库占用的纹理尺寸。
    config.SizePixels = 14.f * (std::min)(scale, 2.f);
    io.FontGlobalScale = (14.f * scale) / config.SizePixels;
    ImFont* font = nullptr;
    for (const auto* file : {"msyh.ttc", "simhei.ttf", "simsun.ttc"}) {
        std::error_code error;
        const auto path = directory / file;
        if (directory.empty() || !std::filesystem::is_regular_file(path, error)) continue;
        font = fonts.AddFontFromFileTTF(path.u8string().c_str(), config.SizePixels, &config, ranges);
        if (font) break;
    }
    if (!font) {
        Logger::Warn("No supported system Chinese font. Using the built-in Latin font.");
        font = fonts.AddFontDefault(&config);
    }
    if (!font || !fonts.Build()) throw std::runtime_error("Could not build the workbench font atlas.");
    // 部分字体不含数学负号，让它至少显示为同一字体的 ASCII 减号。
    if (!font->FindGlyphNoFallback(0x2212)) font->AddRemapChar(0x2212, '-');
    Logger::Info(std::string("Workbench font=") + font->GetDebugName() +
        ", Chinese=" + std::to_string(font->FindGlyphNoFallback(0x4e2d) != nullptr) +
        ", minus=" + std::to_string(font->FindGlyphNoFallback(0x2212) != nullptr) +
        ", UI scale=" + std::to_string(scale));
    scale_ = scale;
    return replace;
}

}
