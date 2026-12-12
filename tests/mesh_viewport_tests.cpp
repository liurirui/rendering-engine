#include <glad.h>
#define GLFW_INCLUDE_NONE
#include <glfw3.h>
#include <Application/MaterialTextures.h>
#include <Editor/EditorUI.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Logger.h>
#include <Engine/RHI/OpenGL/OpenGLRenderContext.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <iostream>
#include <vector>
#include <stdexcept>

using namespace realtimerenderingengine;

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void verifyViewport(GLFWwindow* window) {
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
    auto node = std::make_unique<SceneNode>();
    auto slot = std::make_unique<Mesh>();
    auto& mesh = *slot;
    mesh.source = original;
    mesh.publishGeometry(original);
    mesh.materialAsset = std::make_shared<MaterialAsset>();
    auto otherSlot = std::make_unique<Mesh>(mesh);
    auto& other = *otherSlot;
    other.visible = false;
    auto& transform = node->getTransform();
    node->addMesh(std::move(slot));
    node->addMesh(std::move(otherSlot));
    require(scene.attach(std::move(node)), "viewport scene attachment failed");

    ProjectDocument document(scene, assets, "viewport");
    ModelLoadQueue queue(assets, 1);
    MaterialTextures textures(assets, queue);
    Renderer renderer(context, assets);
    renderer.resize(width, height);
    Camera camera(glm::vec3(0, 0, 3));
    RenderFrameOptions options;
    options.display.enabled = true;
    ModelImportAction modelAction;
    EditorUI editor;
    require(editor.initialize(window, "#version 420 core"), "viewport editor initialization failed");
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    const char* title = "Render Engine Editor";
    std::vector<ImVec2> outline;
    const auto draw = [&](ImGuiID activateNext = 0) {
        editor.beginFrame();
        const auto frame = renderer.renderFrame(scene, camera, options);
        options.resetMotionHistory = false;
        require(frame.displayColor && !frame.displayLensRemapsCoordinates, "scene viewport unavailable");
        editor.draw(renderer, scene, assets, frame, {EditorDisplayContent::Scene}, false,
            options, modelAction, document, textures);
        outline.clear();
        for (const auto& vertex : ImGui::GetBackgroundDrawList()->VtxBuffer) {
            if (vertex.col == IM_COL32(255, 191, 46, 240)) outline.push_back(vertex.pos);
        }
        if (activateNext) ImGui::ActivateItemByID(activateNext);
        editor.render();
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
    io.AddMousePosEvent(point.x, point.y);
    draw();
    require(!io.WantCaptureMouse, "editor panel captured the viewport click");
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    draw();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);

    // 网格控件按槽地址分组，撤销属于面板。导航激活请求由下一帧消费。
    const auto seed = panel->GetID(&mesh);
    draw(ImHashStr("Copy for this slot", 0, seed));
    draw(ImHashStr("Normals", 0, seed));
    require(!document.history().canUndo(), "selection changed geometry before the edit");
    draw(panel->GetID("Undo"));
    const auto edited = mesh.geometryAsset();
    require(edited && edited != original && edited->resource != original->resource &&
        other.geometryAsset() == original && document.history().canUndo() && options.resetMotionHistory,
        "viewport edit did not publish an isolated geometry version");
    for (std::size_t i = 0; i < data.vertices.size(); ++i) {
        require(original->vertices[i].normal == y && edited->vertices[i].normal == (i < 3 ? y : z),
            "normal edit did not match the clicked triangle");
    }
    draw();
    require(mesh.geometryAsset() == original && mesh.resource == original->resource &&
        !document.history().canUndo() && document.history().canRedo() && options.resetMotionHistory,
        "viewport undo did not restore the original geometry");
    require(!outline.empty(), "selected triangle outline missing");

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
} // 匿名命名空间结束

int main() {
    if (!glfwInit()) return 2;
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    GLFWwindow* window = glfwCreateWindow(1152, 1920, "Mesh viewport", nullptr, nullptr);
    if (!window) {
        glfwTerminate();
        return 2;
    }
    glfwMakeContextCurrent(window);
    int code = 0;
    try {
        require(gladLoadGLLoader((GLADloadproc)glfwGetProcAddress), "OpenGL initialization failed");
        Logger::Initialize("logs/mesh-viewport", false);
        verifyViewport(window);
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
