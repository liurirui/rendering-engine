#include <Application/WorkbenchInput.h>
#include <Application/ViewerProfiler.h>
#include <Application/WorkbenchSelection.h>
#include <Assets/AssetIdentity.h>
#include <fstream>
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

void checkSelection() {
    Scene scene("selection");
    const auto node = [&](glm::vec3 position, SceneNode* parent = nullptr) {
        auto object = std::make_unique<SceneNode>("same name");
        auto* result = object.get();
        result->getTransform().setLocalPosition(position);
        check(scene.attach(std::move(object), parent), "attach selection target");
        return result;
    };
    auto* group = node({3, 0, 0});
    auto* lamp = node({-3, 0, 0}, group);
    lamp->setLight(SceneLight{});
    auto* hidden = node({0, 0, 0});
    hidden->setVisible(false);
    node({0, 0, 0}, hidden)->setLight(SceneLight{});
    auto* mist = node({1, 0, 0});
    mist->setFogMedium(FogMedium{});
    node({0, 0, 6})->setLight(SceneLight{});
    scene.updateWorldTransforms();
    WorkbenchSelection selected;
    selected.choose(scene, {lamp->getId()});
    selected.toggleLock();
    selected.choose(scene, {mist->getId()}, false, true);
    check(selected.items().size() == 2 && selected.primary().node == mist->getId() &&
        selected.locked().node == lamp->getId(), "range included hidden or lost pin");
    selected.choose(scene, {mist->getId()}, true);
    check(selected.items().size() == 1 && selected.primary().node == lamp->getId(), "toggle lost primary");
    selected.choose(scene, {mist->getId()}, true);
    selected.choose(scene, {lamp->getId()}, false, true);
    check(selected.items().size() == 2 && selected.primary().node == lamp->getId(), "backward range lost its end");

    PresentedViewport view;
    view.scene = scene.getInstanceId();
    view.layout.image = view.layout.visible = {{240, 76}, {880, 628}};
    view.layout.pixels = {{360, 114}, {1320, 942}};
    view.content = EditorDisplayContent::Scene;
    Camera camera({0, 0, 5});
    view.camera = camera.getView(880.f / 628);
    // 灯在非原点父节点下，世界中心投到逻辑 (680,390)，与物理中心 (1020,585) 不同。
    selected.box(scene, view, {690, 400}, {670, 380}, false, false);
    check(selected.items().size() == 1 && selected.contains(lamp->getId()), "box missed parent offset or included hidden/behind");
    selected.box(scene, view, {790, 380}, {870, 400}, false, true);
    check(selected.items().size() == 2 && selected.contains(mist->getId()), "box did not add local fog");
    view.remapped = true;
    selected.box(scene, view, {250, 80}, {300, 100}, false, false);
    check(selected.items().size() == 2, "remapped image cleared selection");
    view.remapped = false;
    view.layout.visible = {{700, 76}, {420, 628}};
    selected.box(scene, view, {1119, 400}, {240, 370}, false, false);
    check(selected.items().size() == 1 && selected.contains(mist->getId()), "box saw through a panel");
    check(selected.focus(scene, camera, .5f), "could not focus fog");
    const auto clip = camera.getView(.5f).viewProjection() * glm::vec4(2, 1, 1, 1);
    check(std::abs(clip.x) < clip.w && std::abs(clip.y) < clip.w && std::abs(camera.position().x - 1) < .001f,
        "narrow focus clipped the transformed fog");
    selected.choose(scene, {group->getId()});
    check(selected.focus(scene, camera, 1.f) && std::abs(camera.position().x) < .001f, "focus ignored child lamp");
    group->setVisible(false);
    check(!selected.focus(scene, camera, 1.f), "focused a hidden subtree");
    const auto detached = scene.detach(lamp);
    node({0, 0, 0})->setLight(SceneLight{});
    selected.sync(scene);
    check(!selected.locked().node, "pin drifted to a replacement node");
    auto* slotOwner = node({1, 0, 0});
    slotOwner->addMesh(std::make_unique<Mesh>());
    slotOwner->addMesh(std::make_unique<Mesh>());
    const auto slot = slotOwner->getMeshes()[0]->slotId();
    auto* mesh = slotOwner->findMesh(slot);
    selected.choose(scene, {slotOwner->getId(), slot});
    selected.toggleLock();
    check(slotOwner->swapMeshes(slot, slotOwner->getMeshes()[1]->slotId()), "could not reorder slots");
    selected.sync(scene);
    check(selected.primary().mesh(scene) == mesh && selected.locked().mesh(scene) == mesh, "selection followed slot order");
    check(slotOwner->removeMesh(slot), "could not remove pinned slot");
    selected.sync(scene);
    check(selected.items().empty() && !selected.locked().node, "slot selection drifted after removal");
    selected.choose(scene, {mist->getId()});
    Scene next("selection");
    selected.sync(next);
    check(selected.items().empty(), "selection leaked to another scene");
}

void checkRouting() {
    PresentedViewport shown;
    shown.content = EditorDisplayContent::Scene;
    shown.layout.visible = {{240, 76}, {880, 628}};
    WorkbenchInput input;
    input.pointer = {680, 390};
    input.key = WorkbenchKey::Translate;
    const auto route = [&](bool looking = false, bool dragging = false) {
        return routeWorkbench(input, &shown, looking, dragging);
    };
    input.panelKeyboard = true;
    input.rightDown = true;
    check(route().allowLook && route().command == WorkbenchKey::None, "right W also changed tools");
    input.pointer.x = 1120;
    input.panelMouse = true;
    input.wheel = 1.f;
    check(!route().allowLook && route(true).allowLook && !route(true).cameraWheel, "capture or wheel leaked");
    input.rightDown = false;
    input.leftPressed = input.leftDown = true;
    check(!route().beginScene && !route(false, true).cancel, "drag changed owner over a panel");
    input.pointer.x = 680;
    input.panelMouse = false;
    check(route().beginScene && !route().allowLook && !route().cameraWheel, "click also moved camera");
    input.leftPressed = input.leftDown = false;
    input.text = true;
    check(!route().allowLook && route().command == WorkbenchKey::None, "text key became a tool");
    input.text = false;
    check(route().command == WorkbenchKey::Translate, "passive navigation swallowed tool shortcut");
    input.key = WorkbenchKey::DeleteObject;
    check(route().command == WorkbenchKey::DeleteObject && route(true).command == WorkbenchKey::None &&
        route(false, true).command == WorkbenchKey::None, "delete ignored input ownership");
    input.text = true;
    check(route().command == WorkbenchKey::None, "text editing deleted a scene object");
    input.text = false;
    input.popup = true;
    check(route().command == WorkbenchKey::None, "popup let delete through");
    input.popup = false;
    input.key = WorkbenchKey::Escape;
    check(route(false, true).cancel && route(false, true).command == WorkbenchKey::None &&
        route(true).cancel && !route(true).allowLook && route(true).command == WorkbenchKey::None,
        "escape dismissed a layer as well as the gesture");
    input.key = WorkbenchKey::None;
    input.popup = true;
    check(route(false, true).cancel && !route().allowLook, "popup did not preempt release");
    input.popup = false;
    input.focused = false;
    check(route(false, true).cancel && !route().allowLook, "unfocused release committed");
    input.focused = true;
    shown.remapped = true;
    check(route(false, true).cancel && !route().allowLook, "lens preview accepted editing");
    shown.remapped = false;
    shown.layout.presentation = true;
    check(route(false, true).cancel && route().allowLook, "presentation did not separate editing from flight");
}

void checkPanels() {
    Workspace workspace;
    workspace.activate(WorkspacePanel::Graph);
    workspace.activate(WorkspacePanel::Rendering);
    check(workspace.group(DockRegion::Right).active == WorkspacePanel::Rendering &&
        workspace.group(DockRegion::Bottom).active == WorkspacePanel::Graph &&
        workspace.group(DockRegion::Left).active == WorkspacePanel::Hierarchy, "tab changed another group");
}

void checkProfiles() {
    using Region = DockRegion;
    using Panel = WorkspacePanel;
    using Mode = WorkspaceMode;
    const ViewerWindowStatus window{{}, {}, {1440, 900}, {2160, 1350}};
    const auto path = std::filesystem::temp_directory_path() / (newPersistentId() + ".layout");
    Workspace workspace;
    check(workspace.load(path) && !workspace.recovered(), "first use treated as corrupt");
    workspace.dock(Panel::Graph, Region::Left, 0);
    workspace.dock(Panel::Rendering, Region::Right, 0);
    workspace.hide(Panel::Rendering);
    workspace.resize(Region::Left, .2);
    workspace.resize(Region::Bottom, .25);
    workspace.collapse(Region::Right, true);
    const auto checkEdit = [&](const Workspace& state) {
        check(state.group(Region::Left).tabs == std::vector<Panel>{Panel::Graph, Panel::Hierarchy} &&
            state.group(Region::Right).tabs.front() == Panel::Rendering && state.hidden(Panel::Rendering) &&
            state.group(Region::Left).active == Panel::Graph && state.group(Region::Right).collapsed &&
            state.layout(window).image == WorkspaceRect{{288, 76}, {1152, 573}}, "edited layout did not survive");
    };
    checkEdit(workspace);
    workspace.maximized = true;
    check(workspace.layout(window).image == WorkspaceRect{{0, 76}, {1440, 798}}, "maximize kept a dock");
    workspace.maximized = false;
    check(workspace.layout({{}, {}, {920, 640}, {920, 640}}).compact, "narrow mode missing");
    checkEdit(workspace);
    workspace.switchMode(Mode::Debug);
    check(workspace.regionOf(Panel::Graph) == Region::Bottom && !workspace.hidden(Panel::Rendering) &&
        workspace.group(Region::Right).active == Panel::Rendering, "debug shared edit profile");
    workspace.hide(Panel::Graph);
    workspace.switchMode(Mode::Presentation);
    check(!workspace.layout(window).left.size.x && !workspace.layout(window).bottom.size.y, "presentation has docks");
    workspace.maximized = true;
    workspace.temporaryOpen = true;
    check(workspace.dismissLayer() && !workspace.temporaryOpen && workspace.maximized &&
        workspace.dismissLayer() && !workspace.maximized && workspace.mode() == Mode::Presentation &&
        workspace.dismissLayer() && workspace.mode() == Mode::Debug && !workspace.dismissLayer(),
        "Escape consumed more than one layer or lost debug mode");
    workspace.switchMode(Mode::Presentation);
    workspace.activate(Panel::Imports);
    workspace.maximized = true;
    check(workspace.save(path) && workspace.save(path), "could not replace saved file");
    Workspace reopened;
    check(reopened.load(path) && reopened.mode() == Mode::Presentation && !reopened.maximized &&
        reopened.layout(window).bottom.size.y == 170 && reopened.group(Region::Bottom).active == Panel::Imports,
        "presentation profile was not restored");
    reopened.switchMode(Mode::Debug);
    check(reopened.hidden(Panel::Graph), "hidden tab was restored early");
    reopened.switchMode(Mode::Edit);
    checkEdit(reopened);
    reopened.activate(Panel::Rendering);
    check(!reopened.hidden(Panel::Rendering) && reopened.layout(window).right.size.x == 320, "could not restore panel");
    reopened.reset();
    check(reopened.layout(window).image.size == glm::ivec2(880, 628), "reset failed");
    reopened.switchMode(Mode::Debug);
    check(reopened.hidden(Panel::Graph), "reset overwrote another mode");

    // 未知页忽略，缺页补回。旧配置中的离谱比例不得让视口或标签不可达。
    const auto fixture = [&](const char* first) {
        std::ofstream out(path);
        out << "RenderWorkspace 1 0\n" << first << '\n';
        for (int i = 0; i < 8; ++i) out << "0 0 Inspector 0\n";
    };
    fixture("0 99 Unknown 2 Unknown 1 Hierarchy 0");
    check(reopened.load(path) && reopened.group(Region::Left).ratio == .5 &&
        reopened.layout(window).image.size.x >= 320 && reopened.regionOf(Panel::Console) == Region::Bottom,
        "failed to reconcile unknown, missing or oversized settings");
    fixture("0 0 Hierarchy 2 Hierarchy 1 Hierarchy 0");
    check(!reopened.load(path) && reopened.recovered() && reopened.layout(window).image.size == glm::ivec2(880, 628),
        "duplicate tab was not rejected atomically");
    for (auto text : {"RenderWorkspace 1 1\n0 0 Inspector", "RenderWorkspace 2 0", "invalid"}) {
        std::ofstream(path) << text;
        check(!reopened.load(path) && reopened.recovered() && reopened.mode() == Mode::Edit, "bad profile survived");
    }
    std::filesystem::remove(path);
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

void checkDpi() {
    // Win32 的鼠标和客户区都按窗口像素上报。150% 只放大界面常量。
    ViewerWindowStatus window{{}, {}, {2160, 1350}, {2160, 1350}};
    window.uiScale = 1.5f;
    const auto scaled = WorkspaceLayout::arrange(window, true);
    check(scaled.image == WorkspaceRect{{360, 114}, {1320, 942}} && scaled.pixels == scaled.image &&
        scaled.pixelAt({1020, 585}) == glm::ivec2(660, 471) && !scaled.pixelAt({1680, 585}),
        "window DPI changed the normalized pointer twice");
    check(WorkspaceLayout::arrange(window, false).pixels == WorkspaceRect{{0, 0}, {2160, 1350}},
        "no-UI window was reduced by the workbench scale");
    window.logicalSize = window.framebufferSize = {3840, 2160};
    const auto uhd = WorkspaceLayout::arrange(window, true);
    check(uhd.image == WorkspaceRect{{360, 114}, {3000, 1752}} && uhd.pixels == uhd.image &&
        uhd.pixelAt({1860, 990}) == glm::ivec2(1500, 876), "wrong 4K viewport");
    window.logicalSize = window.framebufferSize = {1380, 960};
    const auto compact = WorkspaceLayout::arrange(window, true, true);
    check(compact.compact && !compact.pixelAt({479, 300}) && compact.pixelAt({480, 300}) == glm::ivec2(480, 186),
        "scaled temporary panel did not block the covered viewport");
    Workspace workspace;
    window.logicalSize = window.framebufferSize = {1920, 600};
    workspace.maximized = true;
    check(!workspace.layout(window).compact && workspace.layout(window).needsTemporaryPanels(),
        "maximized window masked short restored dimensions");
    workspace.maximized = false;
    workspace.temporaryOpen = true;
    const auto shortWindow = workspace.layout(window);
    check(shortWindow.compact && shortWindow.visible.origin.x == 480 && !shortWindow.pixelAt({100, 250}),
        "short window cannot show a temporary panel");
    window.logicalSize = window.framebufferSize = {1920, 660};
    check(!workspace.layout(window).compact && workspace.layout(window).bottom.size.y == 180,
        "usable height did not restore the bottom dock");
    window.uiScale = 1.25f;
    window.logicalSize = {1800, 1125};
    window.framebufferSize = {2700, 1688};
    const auto mixed = WorkspaceLayout::arrange(window, true);
    check(mixed.image == WorkspaceRect{{300, 95}, {1100, 784}} &&
        mixed.pixels == WorkspaceRect{{450, 143}, {1650, 1176}}, "mixed DPI and framebuffer scale");
    auto stale = mixed;
    stale.uiScale = 1.f;
    check(!stale.sameImage(mixed), "scale change accepted stale input");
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
    for (auto output : {EditorDisplayContent::TemporalDiagnostic, EditorDisplayContent::FroxelSlice, EditorDisplayContent::GraphPreview, EditorDisplayContent::None}) {
        previous.content = output;
        check(!valid(), "read-only preview accepted a click");
    }
}
}

void verifyViewerProfiler() {
    ViewerProfiler profiler;
    profiler.presented(0., {});
    // 100 个间隔共两秒，最近秩第 50 个仍是 10 ms，第 95 和第 99 个为 30 ms。
    int ms = 0;
    for (int i = 0; i < 100; ++i) {
        ms += i % 2 ? 30 : 10;
        profiler.presented(ms / 1000., {});
    }
    check(profiler.live().fps() == 50. && profiler.live().percentiles() == std::array<float, 3>{10, 30, 30},
        "presentation interval statistics incorrect");
    profiler.toggleFreeze();
    for (int i = 1; i <= 121; ++i) profiler.presented(2. + .025 * i, {});
    check(profiler.display().fps() == 50. && profiler.live().count == 120 && profiler.live().fps() == 40.,
        "freeze or ring wrap changed samples");
    profiler.toggleFreeze();
    check(profiler.display().fps() == 40., "resume lost live samples");
    profiler.reset();
    profiler.presented(500., {});
    check(!profiler.live().count && !profiler.live().fps(), "minimized time counted");
    profiler.presented(500.02, {});
    check(profiler.live().fps() == 50., "recovery interval lost");

    DrawCounter counter;
    counter.record(3, 2, true, 9, true);
    counter.record(3, 1, false, 6, false);
    counter.record(4, 1, false, 0, true, true);
    const auto& stats = counter.stats();
    check(stats.calls == 3 && stats.indirect == 1 && stats.instances == 2 && stats.indices == 9 &&
        stats.vertices == 6 && stats.triangles == 3 && stats.programChanges == 1 && stats.targetChanges == 1,
        "indirect or line draw inflated direct statistics");
}

int main() try {
    verifyViewerProfiler();
    checkRouting();
    checkSelection();
    checkPanels();
    checkProfiles();
    checkMapping();
    checkDpi();
    checkHistory();
    std::cout << "Workspace mapping and presentation history passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
