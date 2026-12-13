#include "VulkanWorkbenchSmoke.h"

#include <Engine/Assets/AssetIdentity.h>
#include <Engine/Renderer/Renderer.h>
#include <RHI/Vulkan/VulkanRenderContext.h>
#include <ImGuiFileDialog.h>
#include <imgui_internal.h>
#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace realtimerenderingengine {
namespace {
constexpr char openTitle[] = "Open meshes, materials and model instances";
constexpr char openKey[] = "OpenProject";
}

VulkanWorkbenchSmoke::VulkanWorkbenchSmoke(VulkanRenderContext& context, AssetManager& viewerAssets)
    : context_(context), assets_(viewerAssets),
      folder_(std::filesystem::u8path(assets_.resolvePath("logs/vulkan-ui-smoke")) / newPersistentId()),
      project_(folder_ / "cold-mip.renderproj"), image_(folder_ / "cold-mip.ppm") {
    std::filesystem::create_directories(folder_);
    // 4×4 纯绿纹理应产生三层 mip，并使场景中大面积木地板变绿。
    std::ofstream output(image_, std::ios::binary);
    output << "P6\n4 4\n255\n";
    for (unsigned pixel = 0; pixel < 16; ++pixel) output.write("\x10\xff\x20", 3);
    output.close();
    if (!output) throw std::runtime_error("Could not write the workbench cold mip fixture.");

    AssetManager fixtureAssets(context_, assets_.getRootPath());
    ViewerSession fixture(fixtureAssets, ViewerSceneKind::Default, ViewerLegacyScene::Vulkan, {}, {});
    TextureVariant variant{{image_.u8string()}, true, {}};
    variant.sampler.mipmapMode = MipmapMode::Linear;
    const auto texture = fixtureAssets.loadVariant(std::move(variant));
    if (!texture || textureMipCount(texture->desc()) != 3 || !fixture.floorTarget() ||
        !editMaterial(fixture.document().history(), fixture.scene(), *fixture.floorTarget(), {{"map.baseColor", texture}}) ||
        !fixture.document().save(project_))
        throw std::runtime_error("Could not save the workbench cold mip project.");
    Logger::Info("Vulkan workbench smoke prepared cold mip project. file=" + project_.u8string());
}

VulkanWorkbenchSmoke::~VulkanWorkbenchSmoke() {
    std::error_code error;
    std::filesystem::remove(project_, error);
    std::filesystem::remove(image_, error);
    std::filesystem::remove(folder_, error);
}

void VulkanWorkbenchSmoke::afterEditorDraw(unsigned frame) {
    if (frame == 0) {
        auto* panel = ImGui::FindWindowByName("Render Engine Editor");
        if (!panel) throw std::runtime_error("Vulkan workbench smoke did not draw the controls.");
        ImGui::ActivateItemByID(panel->GetID("Light Markers"));
    } else if (frame == 2) {
        // 预填真实文件选择器，下一帧定位同一个对话框中的确认按钮。
        IGFD::FileDialogConfig config;
        config.path = folder_.u8string();
        config.fileName = project_.filename().u8string();
        config.flags = ImGuiFileDialogFlags_Modal;
        ImGuiFileDialog::Instance()->OpenDialog(openKey, openTitle, ".renderproj", config);
    } else if (frame == 3) {
        const auto name = std::string(openTitle) + "##" + openKey;
        auto* modal = ImGui::FindWindowByName(name.c_str());
        if (!modal) throw std::runtime_error("Vulkan workbench did not open the actual project dialog.");
        for (auto* child : ImGui::GetCurrentContext()->Windows) {
            if (child->ParentWindow == modal && child->ChildId == modal->GetID(name.c_str())) {
                ImGui::ActivateItemByID(child->GetID("OK##validationdialog"));
                return;
            }
        }
        throw std::runtime_error("Vulkan workbench project dialog has no content window.");
    }
}

std::size_t VulkanWorkbenchSmoke::greenPixels(const RenderedFrame& frame) const {
    if (!frame.displayColor) throw std::runtime_error("Vulkan workbench smoke lost its display texture.");
    const auto pixels = context_.readColorPixels(*frame.displayColor);
    return std::count_if(pixels.begin(), pixels.end(), [](glm::vec4 color) {
        return color.g > color.r + .1f && color.g > color.b + .1f;
    });
}

void VulkanWorkbenchSmoke::verifyOpenedProject(ViewerSession& session) const {
    const auto* floor = session.floorTarget() ? session.floorTarget()->resolve(session.scene()) : nullptr;
    if (!floor) throw std::runtime_error("Vulkan workbench smoke lost its floor target.");
    const auto texture = floor->resolvedMaterial().diffuseMap;
    const auto source = assets_.textureSource(texture);
    Logger::Info("Vulkan cold mip open. status=" + session.document().status() +
        ", texture=" + (source ? source->path : "<none>") +
        ", mip count=" + std::to_string(texture ? textureMipCount(texture->desc()) : 0));
    if (session.document().status() != "Project opened" || session.document().hasUnsavedChanges() ||
        !source || !std::filesystem::equivalent(std::filesystem::u8path(source->path), image_) ||
        textureMipCount(texture->desc()) != 3)
        throw std::runtime_error("Vulkan workbench did not open and bind the cold mip override.");
}

bool VulkanWorkbenchSmoke::afterPresent(unsigned frame, bool cleared, bool uiDrawn, const RenderFrameOptions& options,
    const RenderedFrame& rendered, ViewerSession& session) {
    Logger::Info("Vulkan workbench smoke. frame=" + std::to_string(frame) + ", cleared=" +
        std::to_string(cleared) + ", ui=" + std::to_string(uiDrawn) + ", light markers=" +
        std::to_string(options.debugLightMarkers));
    if (!uiDrawn || cleared != (frame == 1) || options.debugLightMarkers != (frame > 0))
        throw std::runtime_error("Vulkan workbench smoke did not preserve UI input during display fallback.");
    if (frame == 2) originalGreenPixels_ = greenPixels(rendered);
    if (frame == 4) verifyOpenedProject(session);
    if (frame != 5) return false;

    const auto changed = greenPixels(rendered);
    Logger::Info("Vulkan cold mip project green scene pixels. before=" + std::to_string(originalGreenPixels_) +
        ", after=" + std::to_string(changed));
    if (changed < originalGreenPixels_ + 1000)
        throw std::runtime_error("The workbench scene did not draw the opened texture override.");
    return true;
}

}
