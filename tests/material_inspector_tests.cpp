#include <Editor/MaterialInspector.h>
#include <Editor/MeshInspector.h>
#include <Assets/AssetManager.h>
#include <Assets/AssetTypes.h>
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

// 这里验证控件、命令和失败回滚。设备只返回占位句柄，不需要窗口或 OpenGL 上下文。
class InspectorContext final : public OpenGLRenderContext {
public:
    bool rejectClone = false;
    unsigned attempts = 0;

    std::unique_ptr<Geometry> createGeometry(const GeometryDesc&, const void*, const void*) override {
        return std::make_unique<Geometry>();
    }
    std::unique_ptr<Geometry> cloneGeometry(const Geometry&, const VertexLayout&, const std::vector<VertexPatch>&) override {
        ++attempts;
        if (rejectClone) return {};
        return std::make_unique<Geometry>();
    }
};

void verifyMeshInspector() {
    InspectorContext context;
    AssetManager assets(context, ".");
    Scene scene("mesh input");
    EditHistory history;
    MeshInspector inspector;
    std::optional<std::uint32_t> face;
    auto paint = std::make_shared<MaterialAsset>();
    auto stone = std::make_shared<MaterialAsset>();
    paint->name = stone->name = "Finish";
    MeshAsset asset;
    asset.hasNormals = asset.hasTexCoords = true;
    const glm::vec3 y(0, 1, 0), z(0, 0, 1);
    asset.vertices = {
        {{0, 0, 0}, y, {0, 0}}, {{1, 0, 0}, y, {1, 0}}, {{0, 1, 0}, y, {0, 1}},
        {{2, 0, 0}, y, {0, 0}}, {{3, 0, 0}, y, {1, 0}}, {{2, 1, 0}, y, {0, 1}}
    };
    // 面 0 退化。选择首个可用面应得到 1，切到 LOD 1 后只剩绝对面 2。
    asset.indices = {0, 0, 1, 0, 1, 2, 3, 4, 5};
    asset.materials.emplace("paint", paint);
    asset.primitives.push_back({"panel", "paint", {{{0, 9}}, {{6, 3}}}});
    const auto original = assets.loadProceduralMesh("inspector", asset);
    require(original && original->resource, "mesh inspector fixture failed");
    const auto add = [&](bool withGeometry) -> Mesh& {
        auto node = std::make_unique<SceneNode>();
        auto slot = std::make_unique<Mesh>();
        auto& mesh = *slot;
        mesh.materialAsset = withGeometry ? paint : stone;
        if (withGeometry) {
            mesh.source = original;
            mesh.primitiveId = "panel";
            mesh.materialSlot = "paint";
            mesh.publishGeometry(original);
            require(mesh.matchesGeometryRange(), "inspector slot has no LOD");
        }
        node->addMesh(std::move(slot));
        require(scene.attach(std::move(node)), "could not attach inspector slot");
        return mesh;
    };
    auto& first = add(true);
    auto& second = add(true);
    auto& empty = add(false);

    const auto activate = [&](Mesh& mesh, const char* label, const MaterialAsset* material = nullptr) {
        const auto slot = MeshTarget::capture(scene, mesh).value();
        const auto frame = [&](bool schedule) {
            ImGui::NewFrame();
            ImGui::SetNextWindowSize(ImVec2(1000, 3200));
            ImGui::Begin("Mesh inspector");
            // 通过兼容入口定位控件，再从工作台使用的槽入口触发，二者必须沿用同一状态。
            const bool changed = schedule ? inspector.draw(scene, mesh, history, assets, face)
                                          : inspector.draw(scene, slot, history, assets, face);
            if (schedule) {
                ImGui::PushID(&mesh);
                if (material) ImGui::PushID(material);
                ImGui::ActivateItemByID(ImGui::GetID(label));
                if (material) ImGui::PopID();
                ImGui::PopID();
            }
            ImGui::End();
            ImGui::Render();
            return changed;
        };
        require(!frame(true), "passive mesh inspector draw changed the scene");
        return frame(false);
    };
    require(empty.setMaterialOverride("opacity", .4f) && !activate(empty, "Replace material") &&
        activate(empty, "Use", paint.get()) && empty.effectiveMaterialAsset() == paint &&
        empty.originalMaterialAsset() == stone && empty.resolvedMaterial().opacity == .4f &&
        activate(empty, "Restore original") && empty.effectiveMaterialAsset() == stone,
        "material choice lost identity or overrides on a slot without geometry");
    require(activate(empty, "Mesh visible") && !empty.visible && activate(empty, "Isolate") &&
        empty.visible && !first.visible && !second.visible && history.undo(scene) &&
        !empty.visible && first.visible && second.visible && history.undo(scene) && empty.visible,
        "isolation did not undo to the previous visibility");
    require(!activate(first, "Select face") && face == 1 && activate(first, "Next LOD") && !face &&
        first.lod == 1 && !activate(first, "Select face") && face == 2 &&
        activate(first, "Previous LOD") && !face && first.lod == 0 && !activate(first, "Select face") && face == 1,
        "face selection or LOD transition failed");
    history.clear();
    require(!activate(first, "Normals") && !context.attempts && !activate(first, "Copy for this slot"),
        "geometry changed before choosing the edit scope");
    context.rejectClone = true;
    require(!activate(first, "Normals") && context.attempts == 1 && face == 1 &&
        first.geometryAsset() == original && !history.canUndo(), "failed upload changed selection or history");
    context.rejectClone = false;
    require(activate(first, "Normals") && first.geometryAsset() != original && second.geometryAsset() == original &&
        first.geometryAsset()->vertices[0].normal == z && first.geometryAsset()->vertices[3].normal == y &&
        history.undo(scene) && first.geometryAsset() == original, "local face edit escaped the selected slot");
    require(activate(first, "Tangents") && first.hasTangents && !second.hasTangents && history.undo(scene),
        "tangent control did not create an isolated version");
    require(!activate(first, "Whole segment") && !face && !activate(first, "Shared geometry") &&
        activate(first, "Both") && first.geometryAsset() == second.geometryAsset() && second.hasTangents &&
        second.geometryAsset()->vertices[3].normal == z && history.undo(scene) && second.geometryAsset() == original,
        "shared segment edit or undo failed");
    require(!activate(second, "Normals") && history.canRedo(), "new selection inherited an active shared scope");
}

void verifySlotPage() {
    Scene scene("slot pages");
    MeshInspector inspector;
    auto parent = std::make_unique<SceneNode>();
    auto child = std::make_unique<SceneNode>();
    auto* root = parent.get();
    auto* owner = child.get();
    // 每页四槽。父节点的三槽和子节点首槽占满第一页，第二页从子节点的第二槽开始。
    for (int i = 0; i < 3; ++i) {
        parent->addMesh(std::make_unique<Mesh>());
        child->addMesh(std::make_unique<Mesh>());
    }
    require(scene.attach(std::move(parent)) && scene.attach(std::move(child), root), "slot fixture failed");
    const auto* target = owner->getMeshes()[1].get();
    const auto frame = [&](const char* next = nullptr, const Mesh* mesh = nullptr) {
        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2(1000, 3200));
        ImGui::Begin("Slots");
        const auto chosen = inspector.drawSlots(scene, *root, true);
        if (next) {
            if (mesh) ImGui::PushID(mesh);
            ImGui::ActivateItemByID(ImGui::GetID(next));
            if (mesh) ImGui::PopID();
        }
        ImGui::End();
        ImGui::Render();
        return chosen;
    };
    frame("Next page");
    frame();
    frame("Edit slot", target);
    const auto chosen = frame();
    require(chosen && chosen->node == owner->getId() && chosen->mesh(scene) == target,
        "slot page crossed node or slot boundary");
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
    auto* owner = node.get();
    require(scene.attach(std::move(node)), "fixture setup failed");
    const auto slot = MeshTarget::capture(scene, *owner, mesh);
    MaterialInspector inspector;
    EditHistory history;
    // 只验证选择器入口和取消，不创建窗口或提交任何图形命令。
    OpenGLRenderContext context;
    AssetManager assets(context, ".");
    ModelLoadQueue queue(assets, 1);
    MaterialTextures textures(assets, queue);

    // 使用工程内 ImGui 的导航激活接口。下一帧真正执行控件分支，不依赖系统鼠标或固定像素位置。
    bool overRed = false;
    bool overStrength = false;
    auto frame = [&](const char* next, const char* id = nullptr, MaterialScope scope = MaterialScope::Instance) {
        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2(1000, 3200));
        ImGui::Begin("Inspector");
        const auto row = ImGui::GetCursorScreenPos().y;
        bool changed = inspector.drawHistory(scene, history);
        ImGui::SameLine();
        const bool tool = ImGui::Button("Tool");
        require(ImGui::GetItemRectMin().y == row, "material error displaced the next toolbar control");
        if (next && std::string_view(next) == "Hide inspector") {
            require(tool && !inspector.status().empty(), "error disappeared or toolbar stopped responding after tab switch");
            ImGui::End();
            ImGui::Render();
            return false;
        }
        changed |= inspector.draw(scene, slot, history, true, &textures);
        if (next) {
            const bool group = id && !*id;
            if (id) {
                ImGui::PushID(&mesh);
                ImGui::PushID(static_cast<int>(scope));
                if (!group) ImGui::PushID(id);
            }
            ImGui::ActivateItemByID(ImGui::GetID(next));
            if (id) {
                if (!group) ImGui::PopID();
                ImGui::PopID();
                ImGui::PopID();
            }
        }
        ImGui::PushID(&mesh);
        ImGui::PushID(static_cast<int>(MaterialScope::Instance));
        ImGui::PushID("emissiveStrength");
        overStrength = ImGui::GetHoveredID() == ImGui::GetID("Emission multiplier");
        ImGui::PopID();
        ImGui::PushID("emissive");
        ImGui::PushID("Emissive Color");
        overRed = ImGui::GetHoveredID() == ImGui::GetID("##X");
        for (int i = 0; i < 4; ++i) ImGui::PopID();
        ImGui::End();
        ImGui::Render();
        return changed;
    };
    const auto expand = [&](const char* group, MaterialScope scope = MaterialScope::Instance) {
        require(!frame(group, "", scope) && !frame(nullptr), "expanding a group changed the material");
    };
    expand("Surface");
    require(!frame("Choose image", "map.baseColor") && !frame(nullptr) && textures.choosing(),
        "image chooser did not bind the texture action");
    textures.cancel();
    asset->material.workflow = MaterialWorkflow::MetallicRoughness;
    require(!frame("Choose ORM", "map.metallicRoughness") && !frame(nullptr) && textures.choosing(),
        "ORM chooser unavailable");
    textures.cancel();
    asset->material.workflow = MaterialWorkflow::EngineDefault;
    require(!textures.busy() && !history.canUndo(), "cancelled chooser changed history");
    expand("Transparency and transmission");
    require(!frame("Double Sided", "doubleSided"), "initial draw edited selection");
    require(frame("Undo") && mesh.resolvedMaterial().doubleSided && !other.resolvedMaterial().doubleSided,
        "instance control changed both meshes");
    require(frame("Redo") && !mesh.hasMaterialOverrides(), "undo failed");
    require(frame("Reset", "doubleSided") && mesh.resolvedMaterial().doubleSided, "redo failed");
    require(frame("Override", "opacity") && !mesh.hasMaterialOverrides(), "single reset failed");
    require(frame("Shared asset") && mesh.materialInstance->overrides.find("opacity"), "same-value override lost");
    require(!frame(nullptr), "scope switch edited asset");
    expand("Transparency and transmission", MaterialScope::Shared);
    require(!frame("Double Sided", "doubleSided", MaterialScope::Shared), "mode change edited asset");
    require(frame("Only this instance") && mesh.resolvedMaterial().doubleSided && other.resolvedMaterial().doubleSided,
        "shared control did not affect both meshes");
    require(!frame("Reset Material to Asset"), "mode change edited instance");
    require(frame(nullptr) && !mesh.hasMaterialOverrides(), "reset all failed");

    // 定位实际的红色分量控件，再投递鼠标按下、拖动、松开事件。
    expand("Emission");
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
    io.AddMouseButtonEvent(0, false);
    frame("Tool");
    require(!inspector.status().empty(), "missing error after releasing an invalid edit");
    frame("Hide inspector");
    io.AddMousePosEvent(140.f, y);
    // 松开后另起一次拖动，越过 ImGui 的双击输入时间窗。
    const float step = io.DeltaTime;
    io.DeltaTime = io.MouseDoubleClickTime + .1f;
    frame(nullptr);
    io.DeltaTime = step;
    require(overRed, "returning to the inspector lost the red control");
    io.AddMouseButtonEvent(0, true);
    frame(nullptr);
    io.AddMousePosEvent(100.f, y);
    require(!frame(nullptr) && mesh.resolvedMaterial().emissiveColor.r == 0.f, "negative emission accepted after release");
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
    // 模拟发光芯的导入值，单独拖动倍率。一次撤销恢复继承，颜色及其他实例不变。
    const glm::vec3 tint(.58f, .81f, 1.f);
    asset->material.emissiveColor = tint;
    asset->material.emissiveStrength = 21.f;
    for (int row = 0; !overStrength && row < 3200; row += 8) {
        y = float(row);
        io.AddMousePosEvent(140.f, y);
        frame(nullptr);
    }
    require(overStrength, "missing emission multiplier");
    io.AddMouseButtonEvent(0, true);
    frame(nullptr);
    io.AddMousePosEvent(200.f, y);
    require(frame(nullptr) && mesh.resolvedMaterial().emissiveStrength > 21.f &&
        mesh.resolvedMaterial().emissiveColor == tint && other.resolvedMaterial().emissiveStrength == 21.f &&
        !mesh.materialInstance->overrides.find("emissive"), "strength drag changed color or shared asset");
    io.AddMouseButtonEvent(0, false);
    frame("Undo");
    require(frame("Redo") && !mesh.hasMaterialOverrides() && frame("Reset", "emissiveStrength") &&
        mesh.resolvedMaterial().emissiveStrength > 21.f && frame(nullptr) &&
        !mesh.hasMaterialOverrides(), "strength history or reset failed");
    verifyMeshInspector();
    verifySlotPage();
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
