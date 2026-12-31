#include "ViewerWindowPresentation.h"

#include <Application/Workspace.h>
#include <Engine/Base/Logger.h>
#include <Engine/Renderer/Renderer.h>
#include <Editor/EditorUI.h>
#include <cstdlib>
#include <fstream>
#include <stdexcept>

namespace realtimerenderingengine {

void collectViewerMeasurements(Renderer& renderer, EditorUI& editor, bool measuredReflections, const char* backend) {
    auto& samples = editor.measurements;
    if (samples.requestClusters) {
        samples.requestClusters = false;
        samples.clusters = renderer.readLastClusterLightMetrics();
    }
    if (!measuredReflections) return;

    samples.reflectionsMeasured = true;
    samples.reflections = renderer.readLastScreenSpaceReflectionMetrics();
    const auto& counts = samples.reflections;
    const auto prefix = std::string(backend) + " Viewer SSR ";
    if (!counts) Logger::Info(prefix + "measurement unavailable for this frame.");
    else if (const auto eligible = counts->eligiblePixels()) {
        Logger::Info(prefix + "hit rate=" + std::to_string(100.0 * counts->hitPixels / eligible) + "% (" +
            std::to_string(counts->hitPixels) + "/" + std::to_string(eligible) + "), trace misses=" +
            std::to_string(counts->missedPixels) + ".");
    } else Logger::Info(prefix + "sample has no eligible opaque pixels.");
}

std::filesystem::path openViewerWorkspace(Workspace& workspace, const ViewerWindowReplay& replay, bool diagnostic) {
    auto directory = replay.workspaceDirectory;
    if (directory.empty()) {
        // 自动回放与窗口测试默认隔离，不能读写日常工作区。
        if (diagnostic || !replay.projectTrace.empty() || !replay.snapshot.empty()) return {};
#ifdef _WIN32
        wchar_t* local = nullptr;
        std::size_t length = 0;
        if (_wdupenv_s(&local, &length, L"LOCALAPPDATA") == 0 && local)
            directory = std::filesystem::path(local) / "RenderEngine";
        std::free(local);
#else
        if (const char* config = std::getenv("XDG_CONFIG_HOME")) directory = std::filesystem::path(config) / "RenderEngine";
        else if (const char* home = std::getenv("HOME")) directory = std::filesystem::path(home) / ".config/RenderEngine";
#endif
    }
    if (directory.empty()) {
        Logger::Warn("No user directory available for the workbench layout.");
        return {};
    }
    const auto file = directory / "workspace.layout";
    if (!workspace.load(file)) Logger::Warn("Resetting invalid workspace layout. path=" + file.u8string());
    return file;
}

void saveViewerWorkspace(const Workspace& workspace, const std::filesystem::path& file) {
    if (!file.empty() && !workspace.save(file))
        Logger::Warn("Cannot save workspace layout. path=" + file.u8string());
}

void writeViewerWindowSnapshot(const std::filesystem::path& path, glm::ivec2 size,
    const std::vector<std::uint8_t>& rgb) {
    if (size.x <= 0 || size.y <= 0 || rgb.size() != std::size_t(size.x) * size.y * 3)
        throw std::runtime_error("Viewer window snapshot has an invalid framebuffer size.");
    std::ofstream output(path, std::ios::binary);
    output << "P6\n" << size.x << " " << size.y << "\n255\n";
    output.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    output.close();
    if (!output) throw std::runtime_error("Could not write Viewer window snapshot. path=" + path.u8string());
}

}
