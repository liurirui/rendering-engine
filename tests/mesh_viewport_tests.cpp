#include <glad.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <Application/MaterialTextures.h>
#include <Editor/EditorUI.h>
#include <Editor/WorkbenchInput.h>
#include <Editor/WorkbenchText.h>
#include <Example/OpenGLWorkbenchUi.h>
#include <Example/ViewerCameraInput.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Logger.h>
#include <Engine/RHI/OpenGL/OpenGLRenderContext.h>
#include <Engine/Renderer/FullscreenQuad.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Renderer/RenderQueue.h>
#include <RHI/Shader.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string_view>
#include <Engine/Scene/Scene.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <vector>
#include <stdexcept>

using namespace realtimerenderingengine;

namespace {
// 选框路径包含 2 像素描边、半像素对齐及抗锯齿边缘。
constexpr float outlineTolerance = 3.f;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void verifyWorkbenchText();

// 隐藏窗口回放与正式工作台使用同一份输入仲裁结果。
void interactWithViewport(EditorUI& editor, Scene& scene, ProjectDocument& document, const PresentedViewport* previous) {
    const auto actions = routeWorkbench(readWorkbenchInput(), previous, false, editor.dragging(document));
    editor.interact(scene, document, previous, actions);
}

void verifyCameraFocus(GLFWwindow* window) {
    GlfwImGuiContext ui;
    require(ui.initialize(window, ImGui_ImplGlfw_InitForOpenGL), "input context unavailable");
    auto& io = ImGui::GetIO();
    require((io.ConfigFlags & ImGuiConfigFlags_NavEnableKeyboard) && !(io.ConfigFlags & ImGuiConfigFlags_NavEnableGamepad),
        "keyboard navigation should not require a joystick service");
    io.IniFilename = nullptr;
    io.Fonts->Build();
    Camera camera(glm::vec3(0, 0, 3));
    FlyCameraController flight(camera);
    PresentedViewport viewport;
    viewport.content = EditorDisplayContent::Scene;
    viewport.layout.visible = {{300, 0}, {800, 800}};
    const glm::vec3 forward{0, 0, 1};
    const auto route = [&](bool right, bool focused = true) {
        auto input = readWorkbenchInput();
        input.focused &= focused;
        input.rightDown = right;
        input.flight = forward;
        return applyCameraInput(flight, routeWorkbench(input, &viewport, flight.isLooking(), false));
    };
    char search[32]{};
    const auto panel = [&](bool text) {
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize({250, 400});
        ImGui::Begin("Inspector");
        if (text) ImGui::SetKeyboardFocusHere();
        ImGui::InputText("Search", search, sizeof(search));
        ImGui::Button("Apply");
        ImGui::End();
        ui.finishFrame();
    };
    ImGui_ImplGlfw_CursorEnterCallback(window, GLFW_TRUE);
    for (int i = 0; i < 3; ++i) {
        ImGui_ImplGlfw_CursorPosCallback(window, 550, 200);
        ui.beginFrame();
        panel(false);
    }
    ui.beginFrame();
    // 已经松开面板控件，键盘导航焦点仍留在面板上。此时没有文本编辑或弹窗。
    require(io.NavActive && io.WantCaptureKeyboard && !ImGui::IsAnyItemActive() && !io.WantCaptureMouse,
        "did not reproduce passive panel navigation focus");
    require(route(false) == glm::vec3(0), "camera moved without a right-button gesture");
    const auto motion = route(true);
    require(flight.isLooking() && motion == forward, "panel navigation focus swallowed camera movement");
    flight.move(motion, .04f);
    require(camera.position().z < 3.f, "camera position did not advance");
    // 飞行跨过真实面板时，ImGui 已在帧首给悬停窗口派发滚轮。相机不能再缩放一次。
    const float initialFov = camera.verticalFov();
    panel(false);
    ImGui_ImplGlfw_CursorPosCallback(window, 80, 130);
    ui.beginFrame();
    panel(false);
    ImGui_ImplGlfw_ScrollCallback(window, 0, 1);
    ui.beginFrame();
    require(io.WantCaptureMouse && io.MouseWheel != 0, "panel wheel event was not delivered");
    require(route(true) == forward, "a panel wheel interrupted flying");
    std::cout << "Captured panel wheel=" << io.MouseWheel << " FOV=" << initialFov << " -> " << camera.verticalFov() << '\n';
    require(camera.verticalFov() == initialFov, "a panel wheel also changed the flying camera");
    panel(false);
    ImGui_ImplGlfw_CursorPosCallback(window, 550, 200);
    ui.beginFrame();
    require(route(true, false) == glm::vec3(0) && !flight.isLooking() && route(true) == glm::vec3(0),
        "focus loss did not cancel capture until release");
    route(false);
    ImGui::OpenPopup("Confirm");
    require(route(true) == glm::vec3(0) && !flight.isLooking(), "camera took control during a popup");
    if (ImGui::BeginPopup("Confirm")) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    route(false);
    panel(false);
    ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
    ui.beginFrame();
    require(ImGui::IsMouseDown(ImGuiMouseButton_Left) && route(true) == glm::vec3(0) && !flight.isLooking(),
        "camera took over a left-button drag");
    panel(false);
    ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
    ui.beginFrame();
    require(route(true) == glm::vec3(0) && !flight.isLooking(), "releasing a drag started an old right-button gesture");
    route(false);
    panel(true);
    for (int i = 0; i < 2; ++i) {
        ui.beginFrame();
        panel(false);
    }
    ui.beginFrame();
    require(io.WantTextInput && route(true) == glm::vec3(0) && !flight.isLooking(),
        "camera took control during text editing");
    panel(false);
    const auto stationary = camera.position();
    for (const auto ch : std::string("WER")) {
        const auto key = static_cast<ImGuiKey>(ImGuiKey_A + (ch - 'A'));
        io.AddKeyEvent(key, true);
        io.AddInputCharacter(ch);
        ui.beginFrame();
        const auto snapshot = readWorkbenchInput();
        const auto actions = routeWorkbench(snapshot, &viewport, flight.isLooking(), false);
        require(snapshot.text && actions.command == WorkbenchKey::None, "text key changed the tool");
        flight.move(applyCameraInput(flight, actions), .04f);
        panel(false);
        io.AddKeyEvent(key, false);
        ui.beginFrame();
        panel(false);
    }
    require(std::string_view(search) == "WER" && camera.position() == stationary, "text editing moved the camera");
    std::cout << "Search=" << search << " camera unchanged, no tool command" << '\n';
    verifyWorkbenchText();

    // 独立探测平台能否初始化，未接手柄也应允许开启导航。初始化失败时下一帧不能继续轮询。
    require(glfwGetError(nullptr) == GLFW_NO_ERROR, "unexpected GLFW error during keyboard input");
    glfwJoystickPresent(GLFW_JOYSTICK_1);
    const bool available = glfwGetError(nullptr) == GLFW_NO_ERROR;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    for (int frame = 0; frame < 2; ++frame) {
        ui.beginFrame();
        panel(false);
        require(bool(io.ConfigFlags & ImGuiConfigFlags_NavEnableGamepad) == available &&
            (io.ConfigFlags & ImGuiConfigFlags_NavEnableKeyboard) && glfwGetError(nullptr) == GLFW_NO_ERROR,
            "gamepad request was not isolated from keyboard input");
    }
    std::cout << "Gamepad service available=" << available << '\n';
}

void verifyWorkbenchText() {
    // 仅模拟中文字符可用，实际字形与布局另由正式窗口回放核对。
    auto* font = ImGui::GetFont();
    require(!chineseUi() && std::string_view(uiText("Undo")) == "Undo", "Latin fallback was lost");
    font->AddRemapChar(0x4e2d, 'A');
    require(chineseUi() && std::string_view(uiText("Undo")) == "撤销" &&
        std::string_view(uiText("map.baseColor")) == "基色贴图" && std::string_view(uiText("TAAU")) == "TAAU",
        "workbench translations are inconsistent");
    Mesh mesh;
    mesh.name = "Viewer Floor";
    auto source = std::make_shared<MeshAsset>();
    source->meshKey = "viewer:default-floor";
    mesh.source = source;
    require(std::string_view(meshCaption(mesh)) == "地板" && mesh.name == "Viewer Floor",
        "display alias changed the source name");
    mesh.sourceModel = std::make_shared<ModelAsset>();
    require(std::string_view(meshCaption(mesh)) == "Viewer Floor", "imported name was translated");
}

glm::vec2 objectOutlineX() {
    const auto inf = std::numeric_limits<float>::infinity();
    glm::vec2 result(inf, -inf);
    for (const auto& vertex : ImGui::GetForegroundDrawList()->VtxBuffer) {
        if (vertex.col != IM_COL32(255, 185, 40, 255)) continue;
        result.x = (std::min)(result.x, vertex.pos.x);
        result.y = (std::max)(result.y, vertex.pos.x);
    }
    return result;
}

// 只记录合成后的窗口后缓冲，行序由 OpenGL 的左下原点转为 PPM 的左上原点。
void capture(const char* name, int width, int height) {
    std::vector<unsigned char> pixels(width * height * 3);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    std::ofstream file(std::string("logs/mesh-viewport/") + name + ".ppm", std::ios::binary);
    file << "P6\n" << width << " " << height << "\n255\n";
    for (int y = height - 1; y >= 0; --y)
        file.write(reinterpret_cast<const char*>(pixels.data() + y * width * 3), width * 3);
    file.close();
    require(bool(file), "could not capture the viewport");
}

void verifyViewport(GLFWwindow* window, const std::filesystem::path& path, bool reopen, bool present) {
    OpenGLRenderContext context;
    int width, height;
    glfwGetFramebufferSize(window, &width, &height);
    context.windowsWidth = width;
    context.windowsHeight = height;
    AssetManager assets(context, ".");
    Scene scene("Viewport selection");
    // 两面不共享顶点，绕序均朝 +Z。初始法线朝 +Y，可区分整段、首面和实际点击的第二面。
    const glm::vec3 y(0, 1, 0), z(0, 0, 1);
    MeshAsset data;
    data.hasNormals = true;
    data.vertices = {
        {{-.55f, -.2f, 0}, y}, {{-.15f, -.2f, 0}, y}, {{-.35f, .4f, 0}, y},
        {{ .15f, -.2f, 0}, y}, {{ .55f, -.2f, 0}, y}, {{ .35f, .4f, 0}, y}
    };
    data.indices = {0, 1, 2, 3, 4, 5};
    const auto original = assets.loadProceduralMesh("viewport", data);
    require(original && original->resource && original->bvh, "viewport geometry unavailable");
    auto node = std::make_unique<SceneNode>("Pair");
    auto slot = std::make_unique<Mesh>();
    auto& mesh = *slot;
    mesh.source = original;
    mesh.publishGeometry(original);
    mesh.publishSourceMaterial(std::make_shared<MaterialAsset>());
    mesh.name = "Front";
    mesh.effectiveMaterialAsset()->name = "Red";
    mesh.effectiveMaterialAsset()->material.emissiveColor = {1, 0, 0};
    auto otherSlot = std::make_unique<Mesh>(mesh);
    auto& other = *otherSlot;
    other.name = "Back";
    other.visible = false;
    other.publishSourceMaterial(std::make_shared<MaterialAsset>());
    other.effectiveMaterialAsset()->name = "Green";
    other.effectiveMaterialAsset()->material.emissiveColor = {0, 1, 0};
    auto& transform = node->getTransform();
    node->addMesh(std::move(slot));
    node->addMesh(std::move(otherSlot));
    require(scene.attach(std::move(node)), "viewport scene attachment failed");

    auto another = std::make_unique<SceneNode>("Another");
    const auto otherNode = another->getId();
    require(scene.attach(std::move(another)), "second node attachment failed");
    ProjectDocument document(scene, assets, "viewport");
    if (reopen) require(document.open(path), "could not reopen viewport project");
    ModelLoadQueue queue(assets, 1);
    MaterialTextures textures(assets, queue);
    Renderer renderer(context, assets);
    renderer.resize(width, height);
    Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.display.enabled = true;
    ModelImportAction modelAction;
    OpenGLWorkbenchUi workbenchUi;
    EditorUI editor;
    require(workbenchUi.initialize(window, "#version 420 core"), "viewport editor initialization failed");
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    const char* title = "Render Engine Editor";
    const auto quad = createFullscreenQuad(context);
    const auto shader = assets.getShaderLibrary().getPassStrict(
        ShaderHandle(ShaderLibrary::ScreenShaderName()), ShaderPassType::Forward);
    require(quad && shader, "presentation resources unavailable");
    std::vector<ImVec2> outline;
    glm::vec2 boxX;
    glm::ivec2 sample{-1, -1};
    unsigned char pixel[4]{};
    const auto layout = WorkspaceLayout::arrange({"OpenGL", {}, {width, height}, {width, height}}, false);
    PresentedViewport previous;
    const auto draw = [&](ImGuiID activateNext = 0, const char* shot = nullptr) {
        glfwPollEvents();
        workbenchUi.beginFrame();
        const auto* presented = previous.matches(layout, scene.getInstanceId(), options.viewId,
            camera.getView(1.f).cameraId, scene.meshEditRevision()) ? &previous : nullptr;
        interactWithViewport(editor, scene, document, presented);
        const auto meshRevision = scene.meshEditRevision();
        const auto frame = renderer.renderFrame(scene, camera, options);
        options.resetMotionHistory = false;
        require(frame.displayColor && !frame.displayLensRemapsCoordinates, "scene viewport unavailable");
        // 与 Viewer 共用呈现着色器。禁用量化抖动，取样点留在三角形内部，远离描边。
        glViewport(0, 0, width, height);
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        glDisable(GL_CULL_FACE);
        shader->use();
        shader->setInt("screenTexture", 0);
        shader->setVec3("outputQuantizationLevels", glm::vec3(0));
        context.bindTexture2D(0, frame.displayColor);
        context.draw(*quad, 0, 6);
        editor.draw(renderer, scene, assets, frame, {EditorDisplayContent::Scene, false, layout},
            options, modelAction, document, textures);
        boxX = objectOutlineX();
        outline.clear();
        for (const auto& vertex : ImGui::GetBackgroundDrawList()->VtxBuffer) {
            if (vertex.col == IM_COL32(255, 191, 46, 240)) outline.push_back(vertex.pos);
        }
        if (activateNext) ImGui::ActivateItemByID(activateNext);
        workbenchUi.render();
        if (shot) {
            glReadPixels(sample.x, sample.y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            std::cout << shot << " RGB=" << int(pixel[0]) << "," << int(pixel[1]) << "," << int(pixel[2]) << '\n';
            if (present) capture(shot, width, height);
        }
        glfwSwapBuffers(window);
        previous = {layout, scene.getInstanceId(), options.viewId, frame.view, EditorDisplayContent::Scene,
            frame.displayLensRemapsCoordinates, meshRevision};
        return frame.view;
    };

    // 首帧创建面板，再将它展开到左侧，确保控件不被裁剪且点击点位于视口内。
    draw();
    auto* panel = ImGui::FindWindowByName(title);
    require(panel != nullptr, "editor panel was not created");
    ImGui::SetWindowPos(title, ImVec2(0, 0));
    ImGui::SetWindowSize(title, ImVec2(540, io.DisplaySize.y));
    const auto view = draw();
    const auto clip = view.viewProjection() * glm::vec4(.35f, 0, 0, 1);
    const ImVec2 point((.5f + .5f * clip.x / clip.w) * io.DisplaySize.x,
        (.5f - .5f * clip.y / clip.w) * io.DisplaySize.y);
    require(clip.w > 0 && point.x > panel->Rect().Max.x && point.x < io.DisplaySize.x &&
        point.y >= 0 && point.y < io.DisplaySize.y, "second triangle is outside the free viewport");
    sample = {int(point.x * width / io.DisplaySize.x), height - 1 - int(point.y * height / io.DisplaySize.y)};
    const auto scale = io.DisplayFramebufferScale;
    std::cout << "Viewport logical=" << io.DisplaySize.x << "x" << io.DisplaySize.y << " framebuffer="
        << width << "x" << height << " scale=" << scale.x << "," << scale.y << " click=" << point.x << "," << point.y
        << " GL=" << glGetString(GL_RENDERER) << " " << glGetString(GL_VERSION) << '\n';
    // 通过窗口后端重放进入与点击事件，避免聚焦窗口的系统鼠标位置覆盖测试坐标。
    ImGui_ImplGlfw_CursorEnterCallback(window, GLFW_TRUE);
    ImGui_ImplGlfw_CursorPosCallback(window, point.x, point.y);
    draw();
    require(!io.WantCaptureMouse, "editor panel captured the viewport click");
    ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
    draw();
    ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);

    draw();
    require(editor.selection().primary().mesh(scene) == &mesh && !editor.selectedFace() && outline.empty(),
        "default viewport click missed the mesh or highlighted a triangle");
    if (!reopen) {
        // 和风汐岛的天空一样，几何仍然显示，视口点选和框选都应穿过。
        auto* background = scene.findNode(editor.selectedNodeId());
        WorkbenchSelection box;
        const glm::vec2 end = glm::vec2(width, height) - 1.f;
        box.box(scene, previous, {1, 1}, end, false, false);
        require(box.contains(background->getId()), "box fixture did not contain the mesh");
        background->setPickable(false);
        ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
        draw();
        ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
        draw(0, "background");
        box.box(scene, previous, {1, 1}, end, false, false);
        require(!editor.selectedNodeId() && box.items().empty() && boxX.x > boxX.y && pixel[0] > pixel[1],
            "background intercepted the click or box, retained its outline or disappeared");
        background->setPickable(true);
    }
    editor.setFacePicking(true);
    ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
    draw();
    ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);

    // 网格控件按槽地址分组，撤销属于面板。导航激活请求由下一帧消费。
    const auto seed = panel->GetID(&mesh);
    ImGui::SetScrollY(panel, 0.f);
    draw();
    require(editor.selectedFace() == 1 && !outline.empty(), "explicit face picking missed the second triangle");
    const auto control = [&](const char* label) { return ImHashStr(label, 0, seed); };
    if (reopen) {
        draw(0, "reopened");
        require(mesh.visible && !other.visible && mesh.geometryAsset() != original && other.geometryAsset() == original &&
            mesh.geometryAsset()->vertices[0].normal == y && mesh.geometryAsset()->vertices[3].normal == z &&
            mesh.effectiveMaterialAsset() == other.effectiveMaterialAsset() && !outline.empty() && pixel[1] > pixel[0] &&
            !document.history().canUndo(), "reopened viewport did not reproduce selection, geometry and material");
        return;
    }
    const auto selectSecondFace = [&] {
        ImGui_ImplGlfw_CursorPosCallback(window, point.x, point.y);
        draw();
        ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
        draw();
        ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
        draw();
        require(editor.selectedFace() == 1, "second face was not selected again");
    };
    // 清空选择要同时撤去对象框与面轮廓，不能改动几何、可见性或历史。
    io.AddKeyEvent(ImGuiKey_Escape, true);
    draw();
    io.AddKeyEvent(ImGuiKey_Escape, false);
    draw();
    require(!editor.selectedNodeId() && !editor.selectedFace() && outline.empty() && boxX.x > boxX.y &&
        mesh.visible && !document.history().canUndo(), "escape left a selection overlay or edited the scene");
    selectSecondFace();
    for (bool whole : {true, false}) {
        // 先锁面 1 再改整段，反向先锁整段再选默认面 0。换主选后按实际重算的顶点核验范围。
        if (!whole) draw(control("Whole segment"));
        draw(panel->GetID("Lock"));
        draw(control(whole ? "Whole segment" : "Select face"));
        draw();
        require(editor.selection().locked().mesh(scene) == &mesh &&
            (whole ? !editor.selectedFace() : editor.selectedFace() == 0), "locked edit scope not set");
        editor.selectNode(scene, otherNode);
        if (!whole) {
            // 锁面 0，主选 B。从面 1 起拖后取消，再完成一次只覆盖空白中心的框选。
            for (bool cancel : {true, false}) {
                ImGui_ImplGlfw_CursorPosCallback(window, point.x, point.y);
                draw();
                ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
                draw();
                require(editor.selectedFace() == 1, "box did not begin on face 1");
                ImGui_ImplGlfw_CursorPosCallback(window, point.x + 80, point.y + 70);
                draw();
                if (cancel) {
                    io.AddKeyEvent(ImGuiKey_Escape, true);
                    draw();
                    io.AddKeyEvent(ImGuiKey_Escape, false);
                }
                ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
                draw();
                require(editor.selectedNodeId() == (cancel ? otherNode : 0), "unexpected primary after box");
                if (cancel) {
                    draw(control("Copy for this slot"));
                    draw(control("Normals"));
                    draw();
                    const auto copy = mesh.geometryAsset();
                    require(copy != original && copy->vertices[0].normal == z && copy->vertices[3].normal == y &&
                        document.history().undo(scene), "cancelled box changed pinned face");
                } else editor.selectNode(scene, otherNode);
            }
        }
        draw(control("Copy for this slot"));
        draw(control("Normals"));
        draw();
        const auto& copy = mesh.geometryAsset();
        require(copy != original && other.geometryAsset() == original && editor.selectedNodeId() == otherNode &&
            !editor.selectedFace(), "pinned inspector edited the new selection");
        std::cout << "Pinned " << (whole ? "whole" : "face 0") << " z normals=" <<
            copy->vertices[0].normal.z << "," << copy->vertices[3].normal.z << '\n';
        for (unsigned i = 0; i < 6; ++i)
            require(copy->vertices[i].normal == (whole || i < 3 ? z : y), "locked face scope went stale");
        require(document.history().undo(scene) && mesh.geometryAsset() == original, "pinned edit undo failed");
        if (!whole) {
            // 正常点选仍应将锁定范围切换到面 1。
            selectSecondFace();
            editor.selectNode(scene, otherNode);
            draw(control("Normals"));
            draw();
            const auto changed = mesh.geometryAsset();
            require(changed != original && changed->vertices[0].normal == y && changed->vertices[3].normal == z &&
                document.history().undo(scene), "confirmed face did not update pinned scope");
            std::cout << "Pinned cancel and box keep face 0, confirmed click moved to face 1\n";
        }
        draw(panel->GetID("Unlock"));
        draw();
        selectSecondFace();
    }
    draw(control("Mesh visible"), "selected");
    require(!outline.empty(), "selected face outline missing");
    const auto staticRight = view.viewProjection() * glm::vec4(.55f, 0, 0, 1);
    const auto expectedRight = (.5f + .5f * staticRight.x / staticRight.w) * io.DisplaySize.x;
    std::cout << "Static slot outline x=" << boxX.x << ".." << boxX.y << ", expected right=" << expectedRight << '\n';
    require(std::abs(boxX.y - expectedRight) < outlineTolerance,
        "the static slot outline did not match its projected bound");
    require(pixel[0] > pixel[1], "selected face was not presented in red");
    // 场景先于控件绘制，等下一帧显示隐藏结果后再撤销，避免截到不同状态的场景与面板。
    draw();
    draw(0, "hidden");
    require(!mesh.visible && outline.empty() && boxX.x > boxX.y && !pixel[0] && !pixel[1] && !pixel[2],
        "hidden mesh retained a selection outline or covered the black background");
    draw(panel->GetID("Undo"));
    draw(control("Replace material"));
    require(mesh.visible && !document.history().canUndo(), "undo did not restore mesh visibility");
    const auto* asset = other.effectiveMaterialAsset().get();
    const auto green = ImHashData(&asset, sizeof(asset), seed);
    draw(ImHashStr("Use", 0, green));
    draw();
    require(mesh.effectiveMaterialAsset() == other.effectiveMaterialAsset() && mesh.hasMaterialBindingOverride(),
        "mesh inspector did not replace the selected material");
    draw(control("Copy for this slot"), "replaced");
    require(pixel[1] > pixel[0], "replaced material was not presented in green");
    draw(ImHashStr("Normals", 0, seed));
    require(mesh.geometryAsset() == original, "selection changed geometry before the edit");
    draw(panel->GetID("Undo"));
    const auto edited = mesh.geometryAsset();
    require(edited && edited != original && edited->resource != original->resource &&
        other.geometryAsset() == original && document.history().canUndo() && options.resetMotionHistory,
        "viewport edit did not publish an isolated geometry version");
    for (std::size_t i = 0; i < data.vertices.size(); ++i) {
        require(original->vertices[i].normal == y && edited->vertices[i].normal == (i < 3 ? y : z),
            "normal edit did not match the clicked triangle");
    }
    draw(panel->GetID("Redo"));
    require(mesh.geometryAsset() == original && mesh.geometryAsset()->resource == original->resource &&
        mesh.hasMaterialBindingOverride() && document.history().canRedo() && options.resetMotionHistory,
        "viewport undo did not restore the original geometry");
    require(!outline.empty(), "selected triangle outline missing");
    draw();
    require(mesh.geometryAsset() == edited && !document.history().canRedo() && document.save(path),
        "could not save redone face edit");
    draw(0, "saved");

    // 底边在相机前 1，顶点在相机后 .2。近裁剪面交点 y=.025，投影后约在屏高的 20%。
    glm::mat4 crossing(1);
    crossing[0].x = .3f;
    crossing[1] = {0, .1f, 2, 0};
    crossing[3] = {-.105f, 0, 2.4f, 1};
    transform.SetSourceLocalMatrix(crossing);
    draw();
    require(!outline.empty(), "visible part of a near-plane crossing outline was discarded");
    float top = 1.f;
    for (const auto& point : outline) {
        // 描边的抗锯齿外缘允许占用画面外的两个像素。
        require(point.x >= -2 && point.y >= -2 && point.x <= io.DisplaySize.x + 2 &&
            point.y <= io.DisplaySize.y + 2, "unclipped outline extended outside the viewport");
        top = (std::min)(top, point.y / io.DisplaySize.y);
    }
    require(top > .18f && top < .22f, "visible outline did not reach the expected near-plane intersection");
    transform.setLocalPosition({0, 0, 2});
    draw();
    require(outline.empty(), "triangle behind the eye still had a visible outline");
    std::cout << "Selected outline clipped at screen y=" << top << ", fully hidden behind eye\n";
}
void verifyLightingViewport(GLFWwindow* window) {
    OpenGLRenderContext context;
    AssetManager assets(context, ".");
    Scene scene("Lighting viewport");
    auto lamp = std::make_unique<SceneNode>("Spot Light");
    SceneLight value;
    value.type = LightType::Spot;
    value.direction = {.45f, 0, -1};
    lamp->setLight(value);
    const auto id = lamp->getId();
    require(scene.attach(std::move(lamp)), "cannot attach light");
    auto emitter = std::make_unique<SceneNode>("Emitter");
    value.type = LightType::Point;
    emitter->setLight(value);
    emitter->getTransform().setLocalPosition({1, 0, 0});
    const auto pointId = emitter->getId();
    auto slot = std::make_unique<Mesh>();
    slot->publishSourceMaterial(std::make_shared<MaterialAsset>());
    slot->effectiveMaterialAsset()->material.emissiveColor = {1, 0, 0};
    MeshAsset triangle;
    triangle.hasNormals = true;
    triangle.vertices = {{{-.1f, 0, 0}, {0, 0, 1}}, {{.1f, 0, 0}, {0, 0, 1}}, {{0, .1f, 0}, {0, 0, 1}}};
    triangle.indices = {0, 1, 2};
    slot->source = assets.loadProceduralMesh("emitter", triangle);
    require(slot->source && slot->source->resource, "missing emitter mesh");
    slot->publishGeometry(slot->source);
    slot->name = "Emitter";
    auto* body = slot.get();
    emitter->addMesh(std::move(slot));
    require(scene.attach(std::move(emitter)), "cannot attach point light");
    ProjectDocument document(scene, assets, "lights");
    ModelLoadQueue queue(assets, 1);
    MaterialTextures textures(assets, queue);
    Renderer renderer(context, assets);
    Camera camera({0.f, 0.f, 3.f});
    RenderFrameOptions options;
    ModelImportAction model;
    OpenGLWorkbenchUi ui;
    EditorUI editor;
    Workspace workspace;
    require(ui.initialize(window, "#version 420 core"), "lighting editor initialization failed");
    ImGui::GetIO().IniFilename = nullptr;
    ViewerWindowStatus status{"GL", {}, {}, {}};
    glfwGetWindowSize(window, &status.logicalSize.x, &status.logicalSize.y);
    glfwGetFramebufferSize(window, &status.framebufferSize.x, &status.framebufferSize.y);
    PresentedViewport previous;
    const auto draw = [&](EditorDisplayContent content = EditorDisplayContent::Scene) {
        glfwPollEvents();
        ui.beginFrame();
        const auto layout = workspace.layout(status);
        const auto* presented = previous.matches(layout, scene.getInstanceId(), options.viewId,
            camera.getView(1.f).cameraId, scene.meshEditRevision()) ? &previous : nullptr;
        interactWithViewport(editor, scene, document, presented);
        renderer.resize(layout.pixels.size.x, layout.pixels.size.y);
        const auto frame = renderer.renderFrame(scene, camera, options);
        editor.draw(renderer, scene, assets, frame, {content, false, layout}, options, model, document, textures,
            {}, nullptr, nullptr, &workspace);
        unsigned markers = 0;
        for (const auto& vertex : ImGui::GetForegroundDrawList()->VtxBuffer)
            if (vertex.col == IM_COL32(255, 211, 100, 255) || vertex.col == IM_COL32(255, 211, 100, 190)) ++markers;
        ui.render();
        glfwSwapBuffers(window);
        previous = {layout, scene.getInstanceId(), options.viewId, frame.view, content, false, scene.meshEditRevision()};
        return markers;
    };
    draw();
    const auto rect = previous.layout.image;
    const auto middle = glm::vec2(rect.origin) + glm::vec2(rect.size) * .5f;
    ImGui_ImplGlfw_CursorEnterCallback(window, GLFW_TRUE);
    ImGui_ImplGlfw_CursorPosCallback(window, middle.x, middle.y);
    const auto icon = draw();
    ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
    const auto cone = draw();
    ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
    draw();
    require(icon && cone > icon && editor.selectedNodeId() == id && !editor.selectedFace(),
        "spot icon did not select a node and draw the cone");
    const auto activate = [&](const char* label) {
        auto* inspector = ImGui::FindWindowByName("Inspector");
        require(inspector, "missing lighting inspector");
        const auto base = inspector->GetID(std::to_string(editor.selectedNodeId()).c_str());
        ImGui::ActivateItemByID(ImHashStr(label, 0, base));
        draw();
    };
    activate("Light enabled");
    require(!scene.findNode(id)->getLight()->enabled && document.history().undo(scene),
        "spot inspector did not change illumination or record history");
    // 松开时若已出现模态窗口，必须先取消，原有重做分支和保存点不能被截断。
    const auto before = LightingState::capture(*scene.findNode(id));
    auto preview = before;
    preview.position.x = 3.f;
    require(document.lighting().preview(id, preview), "cannot start cancelled lamp preview");
    ui.beginFrame();
    ImGui::OpenPopup("Interruption");
    interactWithViewport(editor, scene, document, &previous);
    require(!document.hasUnsavedChanges() && document.history().canRedo() &&
        LightingState::capture(*scene.findNode(id)) == before, "popup release committed an interrupted preview");
    if (ImGui::BeginPopup("Interruption")) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ui.render();
    draw();
    // 通过资产栏选中点灯的网格槽，折叠网格和材质两段，直接拖动变换中的位置 X。
    auto* assetsPanel = ImGui::FindWindowByName("Assets");
    auto* inspector = ImGui::FindWindowByName("Inspector");
    require(assetsPanel && inspector, "missing asset or inspector window");
    for (auto label : {"Mesh", "Material"}) inspector->StateStorage.SetInt(inspector->GetID(label), 0);
    ImGui::ActivateItemByID(ImHashStr("##Asset", 0, assetsPanel->GetID(body)));
    draw();
    draw();
    require(editor.selectedNodeId() == pointId, "point light mesh slot not selected");
    const auto start = LightingState::capture(*scene.findNode(pointId));
    const float left = inspector->Pos.x + 32.f;
    const float field = inspector->DC.CursorMaxPos.y - ImGui::GetFrameHeight() * .5f -
        2.f * (ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing());
    const auto move = [&](float offset) { ImGui_ImplGlfw_CursorPosCallback(window, left + offset, field); draw(); };
    const auto button = [&](int state) {
        ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, state, 0);
        draw();
    };
    move(0);
    button(GLFW_PRESS);
    move(30);
    const auto lampX = [&] { return scene.findNode(pointId)->getTransform().localPosition().x; };
    std::cout << "Point mesh field=" << left << "," << field << " preview x=" << lampX() << '\n';
    require(document.lighting().previewing() && lampX() > start.position.x, "missing mesh position preview");
    previous = {};
    move(40);
    move(50);
    move(60);
    button(GLFW_RELEASE);
    require(!document.lighting().previewing() && LightingState::capture(*scene.findNode(pointId)) == start &&
        !document.hasUnsavedChanges() && !document.history().canUndo() && document.history().canRedo() &&
        document.history().atSavePoint(), "stale viewport restarted a cancelled lamp gesture");
    // 错开首次按下位置，避免 ImGui 将紧邻的两次按下识别为双击输入数字。
    move(12);
    button(GLFW_PRESS);
    move(37);
    button(GLFW_RELEASE);
    require(lampX() > start.position.x && document.history().undo(scene) && !document.hasUnsavedChanges(),
        "fresh press did not commit exactly once");
    std::cout << "Point mesh cancel saved=1 redo=1, fresh gesture undone once\n";
    editor.selectNode(scene, id);
    draw();
    activate("Duplicate component");
    const auto copy = editor.selectedNodeId();
    require(copy != id && scene.findNode(copy) && scene.findNode(copy)->getLight(), "duplicate did not select a new light");
    activate("Remove component");
    require(!scene.findNode(copy) && !editor.selectedNodeId() && document.history().undo(scene) && scene.findNode(copy),
        "remove did not clear selection or undo");
    const auto pressDelete = [&] {
        // 先呈现目标，让上一次按钮激活或撤销产生的视口变化结算。
        draw();
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Delete, true);
        draw();
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Delete, false);
        draw();
    };
    editor.selectNode(scene, copy);
    pressDelete();
    require(!editor.selectedNodeId() && !scene.findNode(copy), "delete did not remove the standalone light");
    require(document.history().undo(scene) && scene.findNode(copy) && scene.findNode(copy)->getLight(),
        "undo did not restore the standalone light");
    editor.selectNode(scene, pointId);
    pressDelete();
    require(editor.selectedNodeId() == pointId && scene.findNode(pointId)->getLight(),
        "delete stripped the light from an emitter mesh");
    editor.selectNode(scene, 0, false);
    require(draw(EditorDisplayContent::FroxelSlice) == 0, "light icon appeared in a fog slice");
    ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
    draw();
    require(!editor.selectedNodeId(), "a diagnostic image accepted a light pick");
    ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
    draw();
    workspace.activate(WorkspacePanel::Environment);
    draw();
    auto* environment = ImGui::FindWindowByName("Environment");
    require(environment, "missing environment panel");
    environment->StateStorage.SetInt(environment->GetID(uiText("Particle emitters")), 1);
    draw();
    ImGui::ActivateItemByID(environment->GetID(uiText("Add emitter")));
    draw();
    document.sampleParticles(0.);
    const auto emitterId = editor.selectedNodeId();
    require(document.nodeEffect(emitterId) && document.nodeEffect(emitterId)->emitter &&
        scene.billboards() && scene.billboards()->size() == 48,
        "adding a particle emitter did not publish its instances");
    draw();
    pressDelete();
    document.sampleParticles(0.);
    require(!scene.findNode(emitterId) && !scene.billboards() && !editor.selectedNodeId() &&
        document.history().undo(scene) && document.nodeEffect(emitterId), "emitter deletion or undo failed");
    require(document.history().undo(scene), "emitter undo failed");
    document.sampleParticles(0.);
    require(!scene.billboards() && !scene.findNode(emitterId), "emitter undo retained instances");

    // 通过检查器本身切换分层和恢复默认值，不能只验证文档中的参数。
    const auto storm = document.createGroup("Storm");
    const auto rain = document.createGroup("Rain", WeatherKind::Rain);
    const auto cloud = document.createGroup("Overcast", WeatherKind::Overcast);
    require(storm && rain && cloud && document.reparent({rain, cloud}, storm, ProjectDocument::Keep::Local),
        "cannot set up weather inspector");
    workspace.activate(WorkspacePanel::Inspector);
    editor.selectNode(scene, storm);
    draw();
    inspector = ImGui::FindWindowByName("Inspector");
    require(inspector, "missing effect inspector");
    ImGui::ActivateItemByID(ImHashStr("##visible", 0, inspector->GetID(scene.findNode(rain))));
    draw();
    require(!document.visibleWeather().has(WeatherKind::Rain) && document.visibleWeather().hasAtmosphere() &&
        document.history().undo(scene), "weather child visibility affected sibling");
    require(document.editWeather(rain, {.25f, 2.f, .8f}), "weather controls rejected");
    editor.selectNode(scene, rain);
    draw();
    activate(uiText("Reset weather layer"));
    require(document.nodeEffect(rain)->controls.speed == 1.f && document.history().undo(scene) &&
        document.nodeEffect(rain)->controls.size == .8f, "weather inspector did not reset and undo");
    activate(uiText("Delete object"));
    require(!editor.selectedNodeId() && !scene.findNode(rain) && scene.findNode(cloud) &&
        !document.visibleWeather().has(WeatherKind::Rain), "inspector did not delete just the weather layer");
    require(document.history().undo(scene) && scene.findNode(rain) && scene.findNode(rain)->getParent() == scene.findNode(storm) &&
        document.nodeEffect(rain) && document.nodeEffect(rain)->controls.size == .8f, "weather layer undo lost parent or settings");
    const auto wet = document.createGroup("Wet", WeatherKind::WetGround);
    editor.selectNode(scene, wet);
    draw();
    activate(uiText("Follow precipitation"));
    require(!document.nodeEffect(wet)->controls.automatic && document.history().undo(scene) &&
        document.nodeEffect(wet)->controls.automatic, "surface layer did not switch to manual and undo");
    draw();
    workspace.switchMode(WorkspaceMode::Presentation);
    require(draw() == 0, "presentation included an editing marker");
    std::cout << "Lighting editor icon/cone vertices=" << icon << '/' << cone << ", preview and presentation clean\n";
}

void verifyModelPicking() {
    OpenGLRenderContext context;
    AssetManager assets(context, ".");
    Scene scene("Model selection");
    ProjectDocument document(scene, assets, "model-selection");
    const auto model = assets.loadModelAsset("resources/objects/showroom/Scissor.gltf");
    require(bool(model), "could not import the sports car");
    const auto group = document.createGroup("Garage");
    const auto car = document.addModel(*model);
    require(group && car && document.reparent({car}, group, ProjectDocument::Keep::Local),
        "could not place a car under a group");
    scene.updateWorldTransforms();

    // 相机从车前朝 -Z 看，中心射线穿过车头，目标节点由几何命中确定。
    Camera camera({0.f, .61f, 6.f});
    PresentedViewport view;
    view.scene = scene.getInstanceId();
    view.meshRevision = scene.meshEditRevision();
    view.layout.image = view.layout.visible = {{0, 0}, {800, 600}};
    view.camera = camera.getView(4.f / 3.f);
    view.content = EditorDisplayContent::Scene;
    const glm::vec2 point(400, 300);
    const auto hit = scene.pickViewport(view.camera, point, {800, 600});
    require(hit && hit->hasFace && hit->node != car, "car ray missed the imported child");

    EditorUI editor;
    const auto click = [&](bool alt) {
        WorkbenchInput input;
        input.pointer = point;
        input.alt = alt;
        input.leftPressed = input.leftDown = true;
        editor.interact(scene, document, &view, routeWorkbench(input, &view, false, false));
        input.leftPressed = input.leftDown = false;
        editor.interact(scene, document, &view, routeWorkbench(input, &view, false, true));
    };
    click(false);
    const auto& selection = editor.selection();
    require(selection.primary() == SelectionItem{car} && !editor.selectedFace(), "car click selected a child or the garage");
    click(true);
    require(selection.primary() == SelectionItem{hit->node, hit->slot} && !editor.selectedFace(),
        "Alt click did not preserve the hit slot");
    editor.setFacePicking(true);
    click(false);
    require(selection.primary() == SelectionItem{hit->node, hit->slot} && editor.selectedFace() == hit->face,
        "face picking lost the underlying car triangle");

    Workspace workspace;
    const ViewerWindowStatus status{"GL", {}, {1280, 720}, {1280, 720}};
    WorkbenchInput escape;
    escape.key = WorkbenchKey::Escape;
    const auto actions = routeWorkbench(escape, &view, false, false);
    workspace.maximized = true;
    require(!editor.workspaceActions(workspace, status, actions) && !workspace.maximized && editor.selectedFace(),
        "escape consumed the selection behind the maximized view");
    require(!editor.workspaceActions(workspace, status, actions) && selection.items().empty() && !editor.selectedFace(),
        "escape requested window close or left a face selected");

    WorkbenchSelection box;
    box.box(scene, view, {1, 1}, {799, 599}, false, false, SelectionScope::Object);
    require(box.items().size() == 1 && box.contains(car), "box counted individual car parts");
    box.box(scene, view, {1, 1}, {799, 599}, true, false, SelectionScope::Object);
    require(box.items().empty(), "Ctrl box toggled the car multiple times");
    const auto copy = document.duplicateObject(car);
    const auto* duplicate = scene.findNode(copy);
    require(duplicate && !duplicate->getChildren().empty(), "car copy did not retain its hierarchy");
    // 从精确选中的子槽切回普通 Shift 选取，范围起点也应提升到原车。
    box.choose(scene, {hit->node, hit->slot});
    box.choose(scene, {duplicate->getChildren().front()->getId()}, false, true, SelectionScope::Object);
    require(box.items().size() == 2 && box.contains(car) && box.primary().node == copy,
        "object range crossed into imported children or lost the copy");
}

void verifyAnimationViewport(GLFWwindow* window, bool present) {
    OpenGLRenderContext context;
    int width, height;
    glfwGetFramebufferSize(window, &width, &height);
    context.windowsWidth = width;
    context.windowsHeight = height;
    AssetManager assets(context, ".");
    Scene scene("Viewport animation");
    ProjectDocument document(scene, assets, "animation-viewport");
    const auto asset = assets.loadModelAsset("tests/fixtures/two_joints_morph.gltf");
    require(asset && asset->animations.size() >= 2 && document.attachModel(*asset),
        "animation viewport fixture could not load");
    const auto root = scene.getRootChildren().front()->getId();
    const auto sourceNode = asset->animations[0].tracks.at(1).node;
    const auto* actor = scene.findModelNode(root, sourceNode);
    require(actor && actor->getMeshes().size() == 1, "animation viewport fixture did not have the target mesh");
    for (auto* node : scene.getMeshNodes())
        if (node != actor) node->setVisible(false);
    auto& mesh = *actor->getMeshes().front();
    require(mesh.setMaterialOverride("doubleSided", true) &&
        mesh.setMaterialOverride("emissive", glm::vec3(.85f, .08f, .02f)), "animation viewport material unavailable");

    ModelLoadQueue queue(assets, 1);
    MaterialTextures textures(assets, queue);
    Renderer renderer(context, assets);
    renderer.resize(width, height);
    Camera camera({7.5f, .33f, -6.f}, {0.f, 1.f, 0.f}, 90.f);
    RenderFrameOptions options;
    options.display.enabled = true;
    ModelImportAction modelAction;
    OpenGLWorkbenchUi workbenchUi;
    EditorUI editor;
    require(workbenchUi.initialize(window, "#version 420 core"), "animation editor initialization failed");
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    const auto quad = createFullscreenQuad(context);
    const auto shader = assets.getShaderLibrary().getPassStrict(
        ShaderHandle(ShaderLibrary::ScreenShaderName()), ShaderPassType::Forward);
    require(quad && shader, "animation presentation resources unavailable");

    const auto state = [&]() -> const ModelPlaybackState& { return scene.modelPlayback(root)->state(); };
    const auto shapeWeight = [&]() { return scene.modelMeshPose(*actor, mesh)->morphWeights.at(0); };
    std::vector<unsigned char> latest;
    glm::vec2 boxX;
    std::string drawnText;
    EditorWindowControls* windowControls = nullptr;
    ProjectInteraction* projectUi = nullptr;
    const auto labelLog = "logs/mesh-viewport/" + newPersistentId() + ".txt";
    const auto layout = WorkspaceLayout::arrange({"OpenGL", {}, {width, height}, {width, height}}, false);
    PresentedViewport previous;
    auto content = EditorDisplayContent::Scene;
    const auto draw = [&](double seconds = 0., const char* shot = nullptr, bool inspectLabels = false) {
        glfwPollEvents();
        workbenchUi.beginFrame();
        const auto* presented = previous.matches(layout, scene.getInstanceId(), options.viewId,
            camera.getView(1.f).cameraId, scene.meshEditRevision()) ? &previous : nullptr;
        interactWithViewport(editor, scene, document, presented);
        scene.advanceModelPlaybacks(seconds);
        const auto meshRevision = scene.meshEditRevision();
        const auto frame = renderer.renderFrame(scene, camera, options);
        options.resetMotionHistory = false;
        require(frame.displayColor && renderer.getRenderStats().visibleItems == 1, "animation viewport did not render the actor");
        glViewport(0, 0, width, height);
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        glDisable(GL_CULL_FACE);
        shader->use();
        shader->setInt("screenTexture", 0);
        shader->setVec3("outputQuantizationLevels", glm::vec3(0.f));
        context.bindTexture2D(0, frame.displayColor);
        context.draw(*quad, 0, 6);
        if (inspectLabels) ImGui::LogToFile(0, labelLog.c_str());
        editor.draw(renderer, scene, assets, frame, {content, false, layout},
            options, modelAction, document, textures, {}, windowControls, projectUi);
        boxX = objectOutlineX();
        if (inspectLabels) {
            ImGui::LogFinish();
            std::ifstream log(labelLog, std::ios::binary);
            require(bool(log), "could not capture the rendered animation labels");
            drawnText.assign(std::istreambuf_iterator<char>(log), {});
            log.close();
            std::filesystem::remove(labelLog);
        }
        workbenchUi.render();
        if (shot) {
            const int left = width / 2;
            latest.resize(std::size_t(width - left) * height * 4);
            glReadPixels(left, 0, width - left, height, GL_RGBA, GL_UNSIGNED_BYTE, latest.data());
            if (present) capture(shot, width, height);
            std::cout << "Animation viewport " << shot << ", first="
                      << (state().sample.first ? state().sample.first->seconds : -1.)
                      << ", second=" << (state().sample.second ? state().sample.second->seconds : -1.)
                      << ", blend=" << state().sample.blend << ", morph=" << shapeWeight()
                      << ", playing=" << state().playing << '\n';
        }
        glfwSwapBuffers(window);
        previous = {layout, scene.getInstanceId(), options.viewId, frame.view, content,
            frame.displayLensRemapsCoordinates, meshRevision};
    };

    draw();
    const char* title = "Render Engine Editor";
    auto* panel = ImGui::FindWindowByName(title);
    require(panel != nullptr, "animation panel was not created");
    ImGui::SetWindowPos(title, ImVec2(0, 0));
    ImGui::SetWindowSize(title, ImVec2(520, io.DisplaySize.y));
    draw();
    const auto clip = camera.getView(float(width) / height).viewProjection() * glm::vec4(5.33f, .33f, 0.f, 1.f);
    const ImVec2 point((.5f + .5f * clip.x / clip.w) * io.DisplaySize.x,
        (.5f - .5f * clip.y / clip.w) * io.DisplaySize.y);
    require(point.x > panel->Rect().Max.x && point.x < io.DisplaySize.x && point.y >= 0.f && point.y < io.DisplaySize.y,
        "animation mesh selection crossed the editor panel");
    const auto scale = io.DisplayFramebufferScale;
    const auto view = camera.getView(float(width) / height);
    const auto screenPoint = [&](float worldX, float worldY = 0.f) {
        const auto projected = view.viewProjection() * glm::vec4(worldX, worldY, 0.f, 1.f);
        return glm::vec2((.5f + .5f * projected.x / projected.w) * io.DisplaySize.x,
            (.5f - .5f * projected.y / projected.w) * io.DisplaySize.y);
    };
    const auto checkRight = [&](float worldX) {
        const float expected = screenPoint(worldX).x;
        std::cout << "Animation outline x=" << boxX.x << ".." << boxX.y << ", expected right=" << expected << '\n';
        require(std::abs(boxX.y - expected) < outlineTolerance,
            "selection outline did not follow its projected animated bound");
    };
    std::cout << "Animation viewport logical=" << io.DisplaySize.x << 'x' << io.DisplaySize.y
              << ", framebuffer=" << width << 'x' << height << ", scale=" << scale.x << ',' << scale.y
              << ", click=" << point.x << ',' << point.y << '\n';
    ImGui_ImplGlfw_CursorEnterCallback(window, GLFW_TRUE);
    ImGui_ImplGlfw_CursorPosCallback(window, point.x, point.y);
    draw();
    require(!io.WantCaptureMouse, "animation viewport click was captured by the panel");
    ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
    draw();
    ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
    draw();
    require(editor.selection().primary() == SelectionItem{root} && !editor.selectedFace(),
        "default click did not select the animated model root");
    // 按住 Alt 直接选中蒙皮载体，后续继续验证原有的子槽编辑与姿态选框。
    // GLFW 按键回调会向系统重新读取修饰键，隐藏窗口直接重放合并后的按键与鼠标事件。
    io.AddKeyEvent(ImGuiMod_Alt, true);
    draw();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    draw();
    require(editor.selection().primary().mesh(scene) == &mesh && !editor.selectedFace(),
        "Alt click did not select the animated model slot");
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    io.AddKeyEvent(ImGuiMod_Alt, false);
    // 检查器已移到首屏，旧固定滚动量会把片段下拉框移出可见区。
    ImGui::SetScrollY(panel, 0.f);
    draw(0., "animation-selected");

    const auto activate = [&](ImGuiID id) { ImGui::ActivateItemByID(id); draw(); };
    const auto editScalar = [&](ImGuiID id, const char* value) {
        ImGui::ActivateItemByID(id);
        GImGui->NavNextActivateFlags = ImGuiActivateFlags_PreferInput;
        draw();
        require(ImGui::TempInputIsActive(id), "animation slider did not accept keyboard input");
        for (auto* c = value; *c; ++c) ImGui_ImplGlfw_CharCallback(window, static_cast<unsigned char>(*c));
        draw();
        ImGui_ImplGlfw_KeyCallback(window, GLFW_KEY_ENTER, 0, GLFW_PRESS, 0);
        draw();
        ImGui_ImplGlfw_KeyCallback(window, GLFW_KEY_ENTER, 0, GLFW_RELEASE, 0);
        draw();
    };
    auto& effects = document.effects();
    effects.bind(options);
    const auto baseline = labelLog + ".renderproj";
    require(document.save(baseline) && !document.hasUnsavedChanges(), "effect baseline did not save");
    std::filesystem::remove(baseline);
    auto draft = options;
    draft.display.exposure = 3.f;
    auto& effectHistory = document.history();
    require(effects.edit(draft) && effectHistory.undo(scene) && effects.edit(draft, true), "effect setup failed");
    // 关闭请求在滑动中途打开确认框。保持按下、松开均不应接管原先的重做分支。
    WorkbenchInput input;
    input.leftDown = input.popup = true;
    editor.interact(scene, document, &previous, routeWorkbench(input, &previous, false, true));
    input.leftDown = false;
    editor.interact(scene, document, &previous, routeWorkbench(input, &previous, false, true));
    const bool cancelled = !effects.active() && effectHistory.canRedo() && !document.hasUnsavedChanges() &&
        options.display.exposure == DisplayOptions{}.exposure;
    content = EditorDisplayContent::FroxelSlice;
    activate(panel->GetID("Volumes"));
    activate(panel->GetID("Add volume"));
    const bool readOnly = options.volumeProfiles.empty() && effectHistory.canRedo() && !document.hasUnsavedChanges();
    std::cout << "Effect popup cancelled=" << cancelled << ", fog slice protected=" << readOnly << '\n';
    require(cancelled && readOnly, "popup or fog slice corrupted effect history");
    content = EditorDisplayContent::Scene;
    draw();
    activate(panel->GetID("Add volume"));
    require(options.volumeProfiles.size() == 1 && effectHistory.undo(scene) && !document.hasUnsavedChanges(),
        "same volume action did not work in a normal view");
    activate(panel->GetID("Volumes"));
    content = EditorDisplayContent::TemporalDiagnostic;
    activate(panel->GetID("Display Dither"));
    require(!options.display.dither && effectHistory.canRedo(), "temporal diagnostic edited dither");
    content = EditorDisplayContent::Scene;
    draw();
    draft = options;
    draft.display.lens.enabled = true;
    draft.display.lens.distortion = .1f;
    require(effects.edit(draft), "cannot enable remapping");
    draw();
    require(previous.remapped, "lens did not remap the presentation");
    activate(panel->GetID("Display Lens"));
    require(!options.display.lens.enabled && effectHistory.undo(scene) && effectHistory.undo(scene) &&
        !document.hasUnsavedChanges(), "remapped lens could not be disabled");
    content = EditorDisplayContent::FroxelSlice;
    activate(panel->GetID("Play"));
    require(!state().playing, "read-only view started the animation");
    require(!document.history().canUndo(), "read-only view created a history entry");
    content = EditorDisplayContent::Scene;
    draw();
    draw();
    activate(panel->GetID("Play"));
    require(state().playing && state().sample.first && state().sample.first->clip == 0, "Play did not select the first source clip");
    draw(.25, "animation-playing");
    require(state().sample.first->seconds == .25, "animation host tick did not advance the selected clip");
    // 从正在播放的 A 切到原本零权重的 B，再点回保留着播放位置的 A。
    const auto selectClip = [&](const char* track, int index, const char* label) {
        activate(panel->GetID(track));
        draw();
        require(!GImGui->OpenPopupStack.empty() && GImGui->OpenPopupStack.back().Window,
            "playing clip selector did not open");
        auto* popup = GImGui->OpenPopupStack.back().Window;
        activate(ImHashStr(label, 0, popup->GetID(index)));
    };
    const auto playingA = latest;
    selectClip("Clip B", 1, "Clip 2");
    draw(.125, "animation-switch-b");
    require(state().playing && state().sample.blend == 1.f && state().sample.second &&
        state().sample.second->seconds == .125 && state().sample.first->seconds == .25 && latest != playingA,
        "choosing the inactive B clip left A on screen");
    selectClip("Clip A", 0, "Example");
    require(state().playing && state().sample.blend == 0.f && state().sample.first->seconds == .25,
        "reselecting A did not resume its saved time");
    require(document.history().undo(scene) && state().sample.blend == 1.f &&
        document.history().undo(scene) && !state().sample.second && state().sample.blend == 0.f,
        "switching a clip and its weight was not a single edit");
    draw();
    activate(panel->GetID("Pause"));
    draw(.125, "animation-paused");
    const auto paused = latest;
    require(!state().playing && state().sample.first->seconds == .25, "Pause did not stop the active timeline");
    activate(panel->GetID("Step 1/30 s"));
    draw(0, "animation-stepped");
    require(std::abs(state().sample.first->seconds - (.25 + 1. / 30.)) < 1e-9 && latest != paused,
        "single-step did not update both the timeline and the back buffer");

    require(asset->animations[1].name.empty(), "animation viewport requires an unnamed second clip");
    activate(panel->GetID("Clip B"));
    draw(0., "animation-clip-options", true);
    require(!GImGui->OpenPopupStack.empty() && GImGui->OpenPopupStack.back().Window,
        "the second clip selector did not open");
    auto* clips = GImGui->OpenPopupStack.back().Window;
    require(drawnText.find("Clip 2") != std::string::npos && drawnText.find("Example") != std::string::npos,
        "the opened clip selector did not display source and fallback labels");
    const ImGuiID clipId = ImHashStr("Clip 2", 0, clips->GetID(1));
    activate(clipId);
    require(state().sample.second && state().sample.second->clip == 1, "clip selector did not change the source clip");
    draw(0., "animation-clip-selected", true);
    require(GImGui->OpenPopupStack.empty() && drawnText.find("Clip 2") != std::string::npos,
        "the closed clip selector hid the selected fallback label");
    editScalar(panel->GetID("Time B (s)"), "0.5");
    editScalar(panel->GetID("Blend A to B"), "0.5");
    activate(panel->GetID("Loop"));
    editScalar(panel->GetID("Playback Speed"), "2");
    draw(0., "animation-blended");
    const auto blended = latest;
    const auto sampledWeight = shapeWeight();
    // 第一组三角形的局部最左顶点 x=2，绑定空间另加 3，morph 增量是单位 X。
    checkRight(5.f + sampledWeight);
    require(state().sample.second->seconds == .5 && state().sample.blend == .5f &&
        !state().looping && state().rate == 2. && blended != paused, "animation controls did not update the mixed pose");

    activate(panel->GetID("Morph Targets"));
    const auto binding = scene.modelMorphAttachment(actor->getId(), mesh.slotId());
    require(bool(binding), "the viewport did not resolve the morph mesh slot");
    const auto morphSeed = panel->GetID(0);
    const auto& target = mesh.source->deformation->morphTargets.at(0);
    require(target.name.empty(), "animation viewport requires an unnamed morph target");
    editScalar(ImHashStr("Target 1", 0, morphSeed), ".75");
    draw(0., "animation-morph", true);
    require(drawnText.find("Target 1") != std::string::npos, "the morph slider hid the fallback label");
    require(state().morphOverrides.at({binding->node, binding->attachment, 0}) == .75f &&
        shapeWeight() == .75f && latest != blended, "morph slider did not affect the instance and back buffer");
    checkRight(5.75f);
    content = EditorDisplayContent::FroxelSlice;
    activate(ImHashStr("Use Animation", 0, morphSeed));
    require(!state().morphOverrides.empty() && shapeWeight() == .75f, "read-only view cleared the manual morph");
    content = EditorDisplayContent::Scene;
    draw();
    draw();
    activate(ImHashStr("Use Animation", 0, morphSeed));
    draw(0., "animation-morph-reset");
    require(state().morphOverrides.empty() && shapeWeight() == sampledWeight && latest == blended,
        "clearing the control did not restore the sampled pose and its presentation");
    checkRight(5.f + sampledWeight);
    std::cout << "Animation viewport labels: Clip 2 in the options and selected preview, Target 1 on the morph slider\n";

    // 只显示首面，固定 morph 权重。首关节末键比初值多沿 X 平移 1。
    mesh.range = MeshRange{0, 3};
    ModelPlaybackState bone;
    bone.sample.first = ModelClipSample{0, 0.};
    bone.looping = false;
    bone.morphOverrides[{binding->node, binding->attachment, 0}] = .25f;
    require(scene.setModelPlayback(root, bone), "could not pose the bounded bone fixture");
    draw(0., "animation-bone-start");
    checkRight(5.25f);
    require(std::abs(boxX.x - screenPoint(6.25f).x) < outlineTolerance, "the outline included faces beyond the current range");
    require(scene.stepModelPlayback(root, 1.), "could not reach the last bone key");
    draw(0., "animation-bone-end");
    checkRight(6.25f);
    require(std::abs(boxX.x - screenPoint(7.25f).x) < outlineTolerance, "the bone moved only one side of the outline");

    const auto* modelRoot = scene.findNode(root);
    const auto slotBounds = scene.visibleWorldBounds(*actor, &mesh);
    const auto ownBounds = scene.visibleNodeMeshBounds(*actor);
    const auto subtreeBounds = scene.visibleWorldBounds(*modelRoot);
    require(ownBounds.min == slotBounds.min && ownBounds.max == slotBounds.max &&
        !scene.visibleNodeMeshBounds(*modelRoot).isValid(), "box selection included a child or missed its own skin");
    require(slotBounds.min.x > 6.f && slotBounds.min == subtreeBounds.min && slotBounds.max == subtreeBounds.max,
        "the moved slot overlapped its bind bounds or the subtree included hidden meshes");
    const glm::vec2 viewport(io.DisplaySize.x, io.DisplaySize.y);
    const auto hit = scene.pickViewport(view, screenPoint(6.55f, .33f), viewport);
    require(hit && hit->node == actor->getId() && hit->slot == mesh.slotId() && !hit->hasFace &&
        !scene.pickViewport(view, screenPoint(5.55f, .33f), viewport),
        "the moved outline and posed object picking disagreed");

    // 编辑关节局部变换时播放器采样不变，仍须放弃旧包围盒。
    auto* joint = scene.findModelNode(root, asset->animations[0].tracks[0].node);
    require(joint != nullptr, "could not resolve the bone for the cache invalidation check");
    joint->getTransform().setLocalPosition({-.25f, 0.f, 0.f});
    draw(0., "animation-bone-edit");
    checkRight(6.f);
    for (auto* sibling : scene.getMeshNodes()) {
        if (sibling == actor) continue;
        sibling->setVisible(true);
        const auto siblingBounds = scene.visibleWorldBounds(*sibling);
        const auto actorBounds = scene.visibleWorldBounds(*actor, &mesh);
        const auto combined = scene.visibleWorldBounds(*modelRoot);
        require(siblingBounds.isValid() && combined.min == (glm::min)(siblingBounds.min, actorBounds.min) &&
            combined.max == (glm::max)(siblingBounds.max, actorBounds.max),
            "parent selection did not combine both visible animated children");
        sibling->setVisible(false);
        break;
    }
    ViewerPresentationSettings presentationSettings{true, 60};
    EditorWindowControls presentationControls{presentationSettings, {"OpenGL", "Requested interval 1",
        {width, height}, {width, height}}};
    windowControls = &presentationControls;
    ImGui::SetScrollY(panel, 0.f);
    draw();
    activate(panel->GetID("Window presentation"));
    const auto limitId = panel->GetID("Frame limit (FPS)");
    editScalar(limitId, "-1");
    draw(0., nullptr, true);
    std::cout << "Typed frame limit -1 -> " << presentationSettings.frameLimit << '\n';
    require(presentationSettings.frameLimit == 0 && drawnText.find("Frame limit off") != std::string::npos,
        "typed frame limit below zero did not select the visible off state");
    editScalar(limitId, "1001");
    std::cout << "Typed frame limit 1001 -> " << presentationSettings.frameLimit << '\n';
    require(presentationSettings.frameLimit == 1000, "typed frame limit exceeded the upper bound");
    editScalar(limitId, "120");
    require(presentationSettings.frameLimit == 120, "in-range frame limit input did not survive");

    // 父节点和三个同源网格分属不同层级。锁定时不能跳转，解锁后只定位指定槽，保留原实例。
    windowControls = nullptr;
    const auto priorInstance = mesh.materialInstance();
    const auto priorBase = mesh.effectiveMaterialAsset();
    editor.selectNode(scene, root);
    ImGui::SetScrollY(panel, 0.f);
    draw(0., nullptr, true);
    require(!editor.selection().primary().slot && drawnText.find("Material slots") != std::string::npos &&
        drawnText.find("Base material") != std::string::npos && drawnText.find("two_joints_morph.gltf") != std::string::npos,
        "model parent did not display the source and material of its mesh slots");
    const auto editSlot = ImHashStr("Edit slot", 0, panel->GetID(&mesh));
    activate(panel->GetID("Lock"));
    activate(editSlot);
    require(editor.selection().locked().node == root && editor.selectedNodeId() == root,
        "slot navigation replaced a pinned inspector");
    activate(panel->GetID("Unlock"));
    activate(editSlot);
    draw();
    require(editor.selectedNodeId() == actor->getId() && editor.selection().primary().mesh(scene) == &mesh &&
        !editor.selectedFace() && mesh.materialInstance() == priorInstance && mesh.effectiveMaterialAsset() == priorBase,
        "subtree slot navigation missed the requested mesh or changed its binding");

    // 载体在 X=3，实例根在原点。让两处投影都落在面板外，鼠标只命中根的 X 轴。
    camera.setPosition({3.f, .33f, -14.f});
    draw(0., nullptr, true);
    require(drawnText.find("Transform model root") != std::string::npos, "skin placement target was not identified");
    const auto project = [&](float x) {
        const auto p = previous.camera.viewProjection() * glm::vec4(x, 0, 0, 1);
        return glm::vec2((.5f + .5f * p.x / p.w) * viewport.x, (.5f - .5f * p.y / p.w) * viewport.y);
    };
    const auto start = project(1.f);
    const auto end = project(1.5f);
    ImGui_ImplGlfw_CursorPosCallback(window, start.x, start.y);
    draw();
    ImGui_ImplGlfw_KeyCallback(window, GLFW_KEY_W, 0, GLFW_PRESS, 0);
    draw();
    ImGui_ImplGlfw_KeyCallback(window, GLFW_KEY_W, 0, GLFW_RELEASE, 0);
    const NodeTransform carrierBefore(*actor);
    ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
    draw();
    require(document.transforms().active(), "could not grab the model root gizmo through a skinned slot");
    ImGui_ImplGlfw_CursorPosCallback(window, end.x, end.y);
    draw();
    ImGui_ImplGlfw_MouseButtonCallback(window, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
    draw();
    const auto dx = modelRoot->getTransform().localPosition().x;
    std::cout << "Skinned gizmo root dx=" << dx << '\n';
    require(std::abs(dx - .5f) < .03f && !document.transforms().active() && NodeTransform(*actor) == carrierBefore &&
        editor.selection().primary().mesh(scene) == &mesh && document.history().undo(scene),
        "gizmo did not move only the root or lost the selected material slot");

    // 不同载体共享同一个实例根，关节自身仍保留局部操作。
    require(SelectionItem{joint->getId()}.transformNode(scene) == joint, "bare joint lost independent editing");
    bool testedSibling = false;
    for (auto* sibling : scene.getMeshNodes()) {
        if (sibling == actor) continue;
        sibling->setVisible(true);
        const SelectionItem other{sibling->getId()};
        auto& edits = document.transforms();
        require(other.transformNode(scene) == modelRoot && edits.beginPlacement({editor.selection().primary(), other}) &&
            edits.preview({TransformTool::Translate, {}, {1, 0, 0}, 1.f, false}) &&
            modelRoot->getTransform().localPosition().x == 1.f && edits.finish(false),
            "shared skeleton moved more than once");
        sibling->setVisible(false);
        testedSibling = true;
        break;
    }
    require(testedSibling, "missing second skinned carrier");

    // 从父节点跳转到展示网格。触发按钮的同一帧就应显示新检查对象，不能沿用旧节点或旧槽。
    const std::vector<ProjectSceneChoice> choices{{"actor", "Actor", {}}};
    ProjectInteraction interaction{1, choices, "actor", "Actor", {}};
    projectUi = &interaction;
    interaction.subject = actor->getId();
    editor.selectNode(scene, root);
    ImGui::SetWindowSize(title, ImVec2(680, io.DisplaySize.y));
    ImGui::SetScrollY(panel, 0.f);
    draw();
    ImGui::ActivateItemByID(panel->GetID("Inspect subject"));
    draw(0., nullptr, true);
    require(editor.selection().primary().mesh(scene) == &mesh &&
        drawnText.find("Posed bounds only") != std::string::npos, "subject inspector lagged a frame");
    projectUi = nullptr;
    mesh.visible = false;
    require(!scene.visibleNodeMeshBounds(*actor).isValid() && !scene.visibleWorldBounds(*actor, &mesh).isValid() &&
        !scene.visibleWorldBounds(*modelRoot).isValid(),
        "hidden slot remained in its own or its parent's outline");
}
} // 匿名命名空间结束

int main(int argc, char** argv) {
    const bool present = argc == 2 && std::string_view(argv[1]) == "--present";
    if (!glfwInit()) return 2;
    glfwWindowHint(GLFW_VISIBLE, present ? GLFW_TRUE : GLFW_FALSE);
    glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    GLFWwindow* window = glfwCreateWindow(1152, 900, "Mesh viewport", nullptr, nullptr);
    if (!window) {
        glfwTerminate();
        return 2;
    }
    glfwMakeContextCurrent(window);
    int code = 0;
    try {
        require(gladLoadGLLoader((GLADloadproc)glfwGetProcAddress), "OpenGL initialization failed");
        Logger::Initialize("logs/mesh-viewport", false);
        verifyCameraFocus(window);
        const auto path = std::filesystem::path("logs/mesh-viewport") / (newPersistentId() + ".renderproj");
        verifyViewport(window, path, false, present);
        verifyViewport(window, path, true, present);
        verifyModelPicking();
        verifyAnimationViewport(window, present);
        verifyLightingViewport(window);
        if (!present) std::filesystem::remove(path);
        std::cout << "Mesh viewport regression passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        code = 1;
    }
    Logger::Shutdown();
    glfwDestroyWindow(window);
    glfwTerminate();
    return code;
}
