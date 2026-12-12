#include <glad.h>
#define GLFW_INCLUDE_NONE
#include <glfw3.h>
#include <Application/MaterialTextures.h>
#include <Editor/EditorUI.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Logger.h>
#include <Engine/RHI/OpenGL/OpenGLRenderContext.h>
#include <Engine/Renderer/FullscreenQuad.h>
#include <Engine/Renderer/Renderer.h>
#include <RHI/Shader.h>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <Engine/Scene/Scene.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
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
    mesh.materialAsset = std::make_shared<MaterialAsset>();
    mesh.name = "Front";
    mesh.materialAsset->name = "Red";
    mesh.materialAsset->material.emissiveColor = {1, 0, 0};
    auto otherSlot = std::make_unique<Mesh>(mesh);
    auto& other = *otherSlot;
    other.name = "Back";
    other.visible = false;
    other.materialAsset = std::make_shared<MaterialAsset>();
    other.materialAsset->name = "Green";
    other.materialAsset->material.emissiveColor = {0, 1, 0};
    auto& transform = node->getTransform();
    node->addMesh(std::move(slot));
    node->addMesh(std::move(otherSlot));
    require(scene.attach(std::move(node)), "viewport scene attachment failed");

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
    EditorUI editor;
    require(editor.initialize(window, "#version 420 core"), "viewport editor initialization failed");
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    const char* title = "Render Engine Editor";
    const auto quad = createFullscreenQuad(context);
    const auto shader = assets.getShaderLibrary().getPassStrict(
        ShaderHandle(ShaderLibrary::ScreenShaderName()), ShaderPassType::Forward);
    require(quad && shader, "presentation resources unavailable");
    std::vector<ImVec2> outline;
    glm::ivec2 sample{-1, -1};
    unsigned char pixel[4]{};
    const auto draw = [&](ImGuiID activateNext = 0, const char* shot = nullptr) {
        glfwPollEvents();
        editor.beginFrame();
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
        editor.draw(renderer, scene, assets, frame, {EditorDisplayContent::Scene}, false,
            options, modelAction, document, textures);
        outline.clear();
        for (const auto& vertex : ImGui::GetBackgroundDrawList()->VtxBuffer) {
            if (vertex.col == IM_COL32(255, 191, 46, 240)) outline.push_back(vertex.pos);
        }
        if (activateNext) ImGui::ActivateItemByID(activateNext);
        editor.render();
        if (shot) {
            glReadPixels(sample.x, sample.y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            std::cout << shot << " RGB=" << int(pixel[0]) << "," << int(pixel[1]) << "," << int(pixel[2]) << '\n';
            if (present) capture(shot, width, height);
        }
        glfwSwapBuffers(window);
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

    // 网格控件按槽地址分组，撤销属于面板。导航激活请求由下一帧消费。
    const auto seed = panel->GetID(&mesh);
    ImGui::SetScrollY(panel, 650);
    draw();
    const auto control = [&](const char* label) { return ImHashStr(label, 0, seed); };
    if (reopen) {
        draw(0, "reopened");
        require(mesh.visible && !other.visible && mesh.geometryAsset() != original && other.geometryAsset() == original &&
            mesh.geometryAsset()->vertices[0].normal == y && mesh.geometryAsset()->vertices[3].normal == z &&
            mesh.effectiveMaterialAsset() == other.materialAsset && !outline.empty() && pixel[1] > pixel[0] &&
            !document.history().canUndo(), "reopened viewport did not reproduce selection, geometry and material");
        return;
    }
    draw(control("Mesh visible"), "selected");
    require(!outline.empty(), "selected face outline missing");
    require(pixel[0] > pixel[1], "selected face was not presented in red");
    // 场景先于控件绘制，等下一帧显示隐藏结果后再撤销，避免截到不同状态的场景与面板。
    draw();
    draw(0, "hidden");
    require(!mesh.visible && outline.empty() && !pixel[0] && !pixel[1] && !pixel[2],
        "hidden mesh retained a face outline or covered the black background");
    draw(panel->GetID("Undo"));
    draw(control("Replace material"));
    require(mesh.visible && !document.history().canUndo(), "undo did not restore mesh visibility");
    const auto* asset = other.materialAsset.get();
    const auto green = ImHashData(&asset, sizeof(asset), seed);
    draw(ImHashStr("Use", 0, green));
    draw();
    require(mesh.effectiveMaterialAsset() == other.materialAsset && mesh.hasMaterialBindingOverride(),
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
    require(mesh.geometryAsset() == original && mesh.resource == original->resource &&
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
        const auto path = std::filesystem::path("logs/mesh-viewport") / (newPersistentId() + ".renderproj");
        verifyViewport(window, path, false, present);
        verifyViewport(window, path, true, present);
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
