#include <Editor/MaterialInspector.h>
#include <Engine/RHI/OpenGL/OpenGLRenderContext.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <iostream>
#include <stdexcept>

using namespace realtimerenderingengine;

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void run() {
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1100, 3400);
    io.Fonts->Build();
    Scene scene("material input");
    auto node = std::make_unique<SceneNode>();
    auto asset = std::make_shared<MaterialAsset>();
    for (int i = 0; i < 2; ++i) {
        auto mesh = std::make_unique<Mesh>();
        mesh->materialAsset = asset;
        node->addMesh(std::move(mesh));
    }
    auto& mesh = *node->getMeshes()[0];
    auto& other = *node->getMeshes()[1];
    require(scene.attach(std::move(node)), "fixture setup failed");
    MaterialInspector inspector;
    EditHistory history;
    // 只验证选择器入口和取消，不创建窗口或提交任何图形命令。
    OpenGLRenderContext context;
    AssetManager assets(context, ".");
    ModelLoadQueue queue(assets, 1);
    MaterialTextures textures(assets, queue);

    // 使用工程内 ImGui 的导航激活接口。下一帧真正执行控件分支，不依赖系统鼠标或固定像素位置。
    bool overRed = false;
    auto frame = [&](const char* next, const char* id = nullptr, MaterialScope scope = MaterialScope::Instance) {
        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2(1000, 3200));
        ImGui::Begin("Inspector");
        bool changed = inspector.drawHistory(scene, history);
        changed |= inspector.draw(scene, mesh, history, true, &textures);
        if (next) {
            if (id) {
                ImGui::PushID(&mesh);
                ImGui::PushID(static_cast<int>(scope));
                ImGui::PushID(id);
            }
            ImGui::ActivateItemByID(ImGui::GetID(next));
            if (id) {
                ImGui::PopID();
                ImGui::PopID();
                ImGui::PopID();
            }
        }
        ImGui::PushID(&mesh);
        ImGui::PushID(static_cast<int>(MaterialScope::Instance));
        ImGui::PushID("emissive");
        ImGui::PushID("Emissive Color");
        overRed = ImGui::GetHoveredID() == ImGui::GetID("##X");
        for (int i = 0; i < 4; ++i) ImGui::PopID();
        ImGui::End();
        ImGui::Render();
        return changed;
    };
    require(!frame("Choose image", "map.baseColor") && !frame(nullptr) && textures.choosing(),
        "image chooser did not bind the texture action");
    textures.cancel();
    asset->material.workflow = MaterialWorkflow::MetallicRoughness;
    require(!frame("Choose ORM", "map.metallicRoughness") && !frame(nullptr) && textures.choosing(),
        "ORM chooser unavailable");
    textures.cancel();
    asset->material.workflow = MaterialWorkflow::EngineDefault;
    require(!textures.busy() && !history.canUndo(), "cancelled chooser changed history");
    require(!frame("Double Sided", "doubleSided"), "initial draw edited selection");
    require(frame("Undo") && mesh.resolvedMaterial().doubleSided && !other.resolvedMaterial().doubleSided,
        "instance control changed both meshes");
    require(frame("Redo") && !mesh.hasMaterialOverrides(), "undo failed");
    require(frame("Reset", "doubleSided") && mesh.resolvedMaterial().doubleSided, "redo failed");
    require(frame("Override", "opacity") && !mesh.hasMaterialOverrides(), "single reset failed");
    require(frame("Shared asset") && mesh.materialInstance->overrides.find("opacity"), "same-value override lost");
    require(!frame("Double Sided", "doubleSided", MaterialScope::Shared), "mode change edited asset");
    require(frame("Only this instance") && mesh.resolvedMaterial().doubleSided && other.resolvedMaterial().doubleSided,
        "shared control did not affect both meshes");
    require(!frame("Reset Material to Asset"), "mode change edited instance");
    require(frame(nullptr) && !mesh.hasMaterialOverrides(), "reset all failed");

    // 定位实际的红色分量控件，再投递鼠标按下、拖动、松开事件。
    frame("Override", "emissive");
    require(frame(nullptr) && mesh.hasMaterialOverrides(), "zero override failed");
    float y = 0.f;
    for (int row = 0; row < 3200; row += 8) {
        io.AddMousePosEvent(140.f, float(row));
        frame(nullptr);
        if (overRed) {
            y = float(row);
            break;
        }
    }
    require(y > 0.f, "could not locate red component");
    io.AddMouseButtonEvent(0, true);
    frame(nullptr);
    io.AddMousePosEvent(100.f, y);
    require(!frame(nullptr) && mesh.resolvedMaterial().emissiveColor.r == 0.f, "negative emission accepted");
    io.AddMousePosEvent(180.f, y);
    require(frame(nullptr), "valid drag after rejection failed");
    const float first = mesh.resolvedMaterial().emissiveColor.r;
    io.AddMousePosEvent(200.f, y);
    require(frame(nullptr) && first > 0 && mesh.resolvedMaterial().emissiveColor.r > first, "drag did not progress");
    io.AddMouseButtonEvent(0, false);
    frame("Undo");
    require(frame("Undo") && mesh.hasMaterialOverrides() && mesh.resolvedMaterial().emissiveColor.r == 0.f,
        "drag merged with previous override or required more than one undo");
    require(frame(nullptr) && !mesh.hasMaterialOverrides(), "override did not remain an independent command");
}
}

int main() {
    ImGui::CreateContext();
    int code = 0;
    try { run(); }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        code = 1;
    }
    ImGui::DestroyContext();
    return code;
}
