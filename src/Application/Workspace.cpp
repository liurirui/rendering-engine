#include "Workspace.h"
#include <Assets/AssetIdentity.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <locale>

namespace realtimerenderingengine {

const char* panelKey(WorkspacePanel panel) {
    switch (panel) {
    case WorkspacePanel::Hierarchy: return "Hierarchy";
    case WorkspacePanel::Inspector: return "Inspector";
    case WorkspacePanel::Environment: return "Environment";
    case WorkspacePanel::Rendering: return "Rendering";
    case WorkspacePanel::Assets: return "Assets";
    case WorkspacePanel::Imports: return "Imports";
    case WorkspacePanel::Console: return "Console";
    case WorkspacePanel::Profiler: return "Profiler";
    case WorkspacePanel::Graph: return "Graph";
    }
    return "";
}

namespace {
using Panel = WorkspacePanel;

double boundedRatio(double ratio) {
    return ratio == 0. ? 0. : std::clamp(ratio, .08, .5);
}

std::optional<Panel> findPanel(const std::string& key) {
    for (auto panel : workspacePanels) if (key == panelKey(panel)) return panel;
    return {};
}
}

Workspace::Workspace() {
    for (auto& profile : profiles_) {
        profile.groups[0] = {{Panel::Hierarchy}, Panel::Hierarchy};
        profile.groups[1] = {{Panel::Inspector, Panel::Environment, Panel::Rendering}, Panel::Inspector};
        profile.groups[2] = {{Panel::Assets, Panel::Imports, Panel::Console, Panel::Profiler, Panel::Graph}, Panel::Assets};
    }
    auto& debug = profiles_[static_cast<unsigned>(WorkspaceMode::Debug)];
    debug.groups[1].active = Panel::Rendering;
    debug.groups[2].active = Panel::Graph;
    for (auto& group : profiles_[static_cast<unsigned>(WorkspaceMode::Presentation)].groups)
        group.collapsed = true;
}

void Workspace::switchMode(WorkspaceMode mode) {
    if (mode == WorkspaceMode::Presentation && mode_ != mode) returnMode_ = mode_;
    mode_ = mode;
    temporaryOpen = maximized = false;
}

bool Workspace::dismissLayer() {
    if (temporaryOpen) temporaryOpen = false;
    else if (maximized) maximized = false;
    else if (mode_ == WorkspaceMode::Presentation) switchMode(returnMode_);
    else return false;
    return true;
}

void Workspace::reset() {
    const Workspace defaults;
    current() = defaults.profiles_[static_cast<unsigned>(mode_)];
    temporaryOpen = maximized = recovered_ = false;
    if (mode_ == WorkspaceMode::Presentation) showPresentationStats = true;
}

const PanelGroup& Workspace::group(DockRegion region) const {
    return profiles_[static_cast<unsigned>(mode_)].groups[static_cast<unsigned>(region)];
}

PanelGroup& Workspace::editGroup(DockRegion region) {
    return current().groups[static_cast<unsigned>(region)];
}

DockRegion Workspace::regionOf(Panel panel) const {
    for (const auto region : dockRegions) {
        const auto& tabs = group(region).tabs;
        if (std::find(tabs.begin(), tabs.end(), panel) != tabs.end()) return region;
    }
    return DockRegion::Left;
}

bool Workspace::hidden(Panel panel) const {
    return profiles_[static_cast<unsigned>(mode_)].hidden.count(panel) != 0;
}

void Workspace::repairActive(DockRegion region) {
    auto& target = editGroup(region);
    const auto& tabs = target.tabs;
    if (!hidden(target.active) && std::find(tabs.begin(), tabs.end(), target.active) != tabs.end()) return;
    for (auto panel : tabs) {
        if (!hidden(panel)) {
            target.active = panel;
            return;
        }
    }
    target.collapsed = true;
}

void Workspace::activate(Panel panel) {
    auto& target = editGroup(regionOf(panel));
    target.active = panel;
    target.collapsed = false;
    current().hidden.erase(panel);
    maximized = false;
}

void Workspace::hide(Panel panel) {
    current().hidden.insert(panel);
    repairActive(regionOf(panel));
}

void Workspace::collapse(DockRegion region, bool collapsed) {
    editGroup(region).collapsed = collapsed;
    repairActive(region);
}

void Workspace::resize(DockRegion region, double ratio) {
    if (std::isfinite(ratio)) editGroup(region).ratio = boundedRatio(ratio);
}

void Workspace::dock(Panel panel, DockRegion region, std::size_t position) {
    const auto original = regionOf(panel);
    auto& source = editGroup(original).tabs;
    const auto iter = std::find(source.begin(), source.end(), panel);
    if (iter == source.end()) return;
    if (original == region && position > std::size_t(iter - source.begin())) --position;
    source.erase(iter);
    repairActive(original);
    auto& tabs = editGroup(region).tabs;
    tabs.insert(tabs.begin() + (std::min)(position, tabs.size()), panel);
    activate(panel);
}

// 先完整检查三个模式，再一次替换。新版本多出的页签忽略，缺少的页签追加到默认区域。
bool Workspace::load(const std::filesystem::path& file) {
    Workspace candidate;
    const auto parse = [&] {
        std::error_code error;
        if (!std::filesystem::exists(file, error)) return !error;
        if (std::filesystem::file_size(file, error) > 64 * 1024 || error) return false;
        std::ifstream input(file, std::ios::binary);
        input.imbue(std::locale::classic());
        std::string tag;
        unsigned version, active;
        if (!(input >> tag >> version >> active) || tag != "RenderWorkspace" ||
            version != 1 || active >= workspaceModes.size()) return false;
        for (const auto mode : workspaceModes) {
            candidate.mode_ = mode;
            std::set<Panel> assigned;
            for (const auto region : dockRegions) {
                auto& group = candidate.editGroup(region);
                std::string selected;
                unsigned count;
                if (!(input >> group.collapsed >> group.ratio >> selected >> count) ||
                    !std::isfinite(group.ratio) || count > 128) return false;
                group.ratio = boundedRatio(group.ratio);
                group.tabs.clear();
                for (unsigned i = 0; i < count; ++i) {
                    bool hidden;
                    std::string key;
                    if (!(input >> key >> hidden)) return false;
                    const auto panel = findPanel(key);
                    if (!panel) continue;
                    if (!assigned.insert(*panel).second) return false;
                    group.tabs.push_back(*panel);
                    if (hidden) candidate.current().hidden.insert(*panel);
                }
                if (auto panel = findPanel(selected)) group.active = *panel;
            }
            const Workspace defaults;
            for (auto panel : workspacePanels) {
                if (!assigned.count(panel)) candidate.editGroup(defaults.regionOf(panel)).tabs.push_back(panel);
            }
            for (auto region : dockRegions) candidate.repairActive(region);
        }
        candidate.mode_ = workspaceModes[active];
        input >> std::ws;
        return input.eof() && !input.bad();
    };
    const bool ok = parse();
    *this = ok ? std::move(candidate) : Workspace{};
    recovered_ = !ok;
    return ok;
}

bool Workspace::save(const std::filesystem::path& file) const {
    std::error_code error;
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), error);
    if (error) return false;
    auto temporary = file;
    temporary += "." + newPersistentId() + ".tmp";
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    output.imbue(std::locale::classic());
    output << "RenderWorkspace 1 " << static_cast<unsigned>(mode_) << '\n' << std::setprecision(17);
    for (const auto& profile : profiles_) {
        for (const auto& group : profile.groups) {
            output << group.collapsed << ' ' << group.ratio << ' ' << panelKey(group.active) << ' ' << group.tabs.size();
            for (auto panel : group.tabs)
                output << ' ' << panelKey(panel) << ' ' << profile.hidden.count(panel);
            output << '\n';
        }
    }
    output.close();
    if (output) {
        std::filesystem::rename(temporary, file, error);
        if (!error) return true;
    }
    std::filesystem::remove(temporary, error);
    return false;
}

bool WorkspaceRect::contains(glm::vec2 position) const {
    const auto local = position - glm::vec2(origin);
    return local.x >= 0 && local.y >= 0 && local.x < size.x && local.y < size.y;
}

WorkspaceLayout WorkspaceLayout::arrange(const ViewerWindowStatus& window, bool workbench, bool temporaryOpen) {
    Workspace defaults;
    defaults.temporaryOpen = temporaryOpen;
    return defaults.layout(window, workbench);
}

int WorkspaceLayout::units(int logicalPixels) const {
    return int(std::round(logicalPixels * uiScale));
}

WorkspaceLayout Workspace::layout(const ViewerWindowStatus& window, bool workbench) const {
    WorkspaceLayout result;
    result.logical = window.logicalSize;
    result.framebuffer = window.framebufferSize;
    const auto w = result.logical.x;
    const auto h = result.logical.y;
    if (w <= 0 || h <= 0 || result.framebuffer.x <= 0 || result.framebuffer.y <= 0) return result;
    if (workbench && std::isfinite(window.uiScale)) result.uiScale = std::clamp(window.uiScale, 1.f, 5.f);
    const auto units = [&](int size) { return result.units(size); };
    if (!workbench || h <= units(120)) {
        result.setImage({{0, 0}, {w, h}});
        return result;
    }

    result.presentation = mode_ == WorkspaceMode::Presentation;
    result.compact = result.needsTemporaryPanels() && !maximized;
    const auto dimension = [&](DockRegion region, int fallback, int minimum, int maximum) {
        const auto& dock = group(region);
        if (result.compact || maximized || dock.collapsed || maximum < minimum) return 0;
        const auto span = region == DockRegion::Bottom ? h : w;
        const int value = dock.ratio ? int(std::round(dock.ratio * span)) : fallback;
        return std::clamp(value, minimum, maximum);
    };
    // 分隔条属于面板边缘。窄窗暂时收起，避免把约束后的尺寸写回用户偏好。
    const int sideLimit = (w - units(320)) / 2;
    const bool small = w <= units(1320);
    const int left = dimension(DockRegion::Left, units(small ? 212 : 240), units(200), sideLimit);
    const int right = dimension(DockRegion::Right, units(small ? 280 : 320), units(240), sideLimit);
    const int bottom = dimension(DockRegion::Bottom, units(h <= units(780) ? 136 : 170), units(112), h - units(320));
    const int status = result.presentation && !showPresentationStats ? 0 : units(26);
    const int top = units(76);
    const int height = h - top - bottom - status;
    result.header = {{0, 0}, {w, units(40)}};
    result.toolbar = {{0, units(40)}, {w, top - units(40)}};
    result.left = {{0, top}, {left, height}};
    result.right = {{w - right, top}, {right, height}};
    result.bottom = {{0, top + height}, {w, bottom}};
    result.status = {{0, h - status}, {w, status}};
    result.setImage({{left, top}, {w - left - right, height}});
    if (result.compact && temporaryOpen && height > units(34)) {
        const int covered = (std::min)(units(320), w);
        result.temporary = {result.image.origin, {covered, height}};
        result.visible.origin.x += covered;
        result.visible.size.x -= covered;
    }
    return result;
}

void WorkspaceLayout::setImage(WorkspaceRect rect) {
    temporary = visible = image = {};
    pixels = {};
    for (int axis = 0; axis < 2; ++axis) {
        if (logical[axis] <= 0 || framebuffer[axis] <= 0 || rect.origin[axis] < 0 ||
            rect.size[axis] <= 0 || rect.size[axis] > logical[axis] - rect.origin[axis]) return;
    }
    const auto edge = [&](glm::ivec2 point) {
        return glm::ivec2(glm::round(glm::dvec2(point) * glm::dvec2(framebuffer) / glm::dvec2(logical)));
    };
    const auto start = edge(rect.origin);
    const auto extent = edge(rect.origin + rect.size) - start;
    if (extent.x <= 0 || extent.y <= 0) return;
    visible = image = rect;
    pixels = {start, extent};
}

std::optional<glm::ivec2> WorkspaceLayout::pixelAt(glm::vec2 position) const {
    if (!visible.contains(position)) return {};
    const auto uv = (glm::dvec2(position) - glm::dvec2(image.origin)) / glm::dvec2(image.size);
    return glm::ivec2(uv * glm::dvec2(pixels.size));
}

bool WorkspaceLayout::sameImage(const WorkspaceLayout& other) const {
    return pixels.size.x > 0 && pixels.size.y > 0 && logical == other.logical && framebuffer == other.framebuffer &&
        uiScale == other.uiScale && image == other.image && pixels == other.pixels && visible == other.visible && presentation == other.presentation;
}

bool PresentedViewport::matches(const WorkspaceLayout& next, std::uint64_t sceneId, RenderViewId viewId,
    std::uint64_t cameraId, std::uint64_t currentMeshRevision) const {
    return content == EditorDisplayContent::Scene && !remapped && scene == sceneId && view == viewId &&
        camera.cameraId == cameraId && meshRevision == currentMeshRevision && layout.sameImage(next);
}

}
