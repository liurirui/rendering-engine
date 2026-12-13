#include <Application/Workspace.h>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace realtimerenderingengine;

namespace {
void check(bool condition, const char* error) {
    if (!condition) throw std::runtime_error(error);
}

WorkspaceLayout screen(glm::ivec2 size, glm::ivec2 pixels) {
    return WorkspaceLayout::arrange({{}, {}, size, pixels}, true);
}

void checkPanels() {
    Workspace workspace;
    workspace.activate(WorkspacePanel::Graph);
    workspace.activate(WorkspacePanel::Rendering);
    check(workspace.group(DockRegion::Right).active == WorkspacePanel::Rendering &&
        workspace.group(DockRegion::Bottom).active == WorkspacePanel::Graph &&
        workspace.group(DockRegion::Left).active == WorkspacePanel::Hierarchy, "tab changed another group");
}

void checkMapping() {
    const auto layout = screen({1440, 900}, {2160, 1350});
    check(layout.image == WorkspaceRect{{240, 76}, {880, 628}} &&
        layout.pixels == WorkspaceRect{{360, 114}, {1320, 942}}, "wrong 150% image");
    // 各点直接按规格算出。右下角最后一个逻辑像素的中心应落在最后一个物理像素。
    check(layout.pixelAt({680, 390}) == glm::ivec2(660, 471) &&
        layout.pixelAt({240, 76}) == glm::ivec2(0) && layout.pixelAt({1119.5f, 76}) == glm::ivec2(1319, 0) &&
        layout.pixelAt({240, 703.5f}) == glm::ivec2(0, 941) &&
        layout.pixelAt({1119.5f, 703.5f}) == glm::ivec2(1319, 941), "image centre or corner moved");
    check(!layout.pixelAt({1120, 390}) && !layout.pixelAt({680, 704}) &&
        !layout.pixelAt({239.99f, 76}) && !layout.pixelAt({240, 75.99f}) &&
        !layout.pixelAt({std::numeric_limits<float>::quiet_NaN(), 77}), "accepted an invalid position");

    auto bars = layout;
    bars.setImage({{240, 100}, {880, 580}});
    check(!bars.pixelAt({680, 99}) && !bars.pixelAt({680, 680}) && bars.pixelAt({680, 100}),
        "letterbox accepted a click");
    check(screen({1280, 720}, {1280, 720}).image == WorkspaceRect{{212, 76}, {788, 482}} &&
        screen({920, 640}, {920, 640}).image == WorkspaceRect{{0, 76}, {920, 538}} &&
        screen({2560, 1440}, {3840, 2160}).pixels == WorkspaceRect{{360, 114}, {3000, 1752}},
        "unexpected normal, compact or 4K viewport");
    check(!screen({0, 0}, {0, 0}).pixelAt({0, 0}), "minimized viewport accepted input");
    const auto overlay = WorkspaceLayout::arrange({{}, {}, {920, 640}, {1380, 960}}, true, true);
    check(!overlay.pixelAt({319, 201}) && overlay.pixelAt({320, 201}) == glm::ivec2(480, 187) &&
        !overlay.sameImage(screen({920, 640}, {1380, 960})), "temporary panel distorted or exposed the covered scene");
    auto odd = screen({1440, 900}, {1800, 1125});
    odd.setImage({{1, 1}, {2, 2}});
    check(odd.pixels == WorkspaceRect{{1, 1}, {3, 3}}, "rounded extent before computing the far edge");
}

void checkHistory() {
    const auto layout = screen({1440, 900}, {2160, 1350});
    Camera camera({0, 0, 3});
    const auto view = camera.getView(1320.f / 942.f);
    PresentedViewport previous{layout, 5, {2, 3}, view, EditorDisplayContent::Scene};
    const auto valid = [&] { return previous.matches(layout, 5, {2, 3}, view.cameraId, 0); };
    check(valid() && !previous.matches(layout, 5, {2, 3}, view.cameraId, 1) &&
        !previous.matches(layout, 6, {2, 3}, view.cameraId, 0) &&
        !previous.matches(layout, 5, {2, 4}, view.cameraId, 0) && !previous.matches(layout, 5, {2, 3}, view.cameraId + 1, 0) &&
        !previous.matches(screen({1440, 900}, {1440, 900}), 5, {2, 3}, view.cameraId, 0),
        "did not reject stale scene, view, camera or DPI");
    auto moved = layout;
    ++moved.image.origin.x;
    check(!previous.matches(moved, 5, {2, 3}, view.cameraId, 0), "same-size moved viewport accepted input");
    camera.setOrientation(0.f, 0.f);
    glm::vec3 origin, direction;
    check(previous.camera.screenRay({440, 314}, {880, 628}, origin, direction) &&
        glm::length(direction - glm::vec3(0, 0, -1)) < 1.e-5f, "assumed the next camera for a presented click");
    previous.remapped = true;
    check(!valid(), "lens remapping accepted a click");
    previous.remapped = false;
    for (auto output : {EditorDisplayContent::TemporalDiagnostic, EditorDisplayContent::FroxelSlice, EditorDisplayContent::None}) {
        previous.content = output;
        check(!valid(), "read-only preview accepted a click");
    }
}
}

int main() try {
    checkPanels();
    checkMapping();
    checkHistory();
    std::cout << "Workspace mapping and presentation history passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
