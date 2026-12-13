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
constexpr std::array markerRgb{128, 64, 192};

bool capturesWindow(unsigned frame) {
    return frame <= 3 || frame == 5;
}
}

VulkanWorkbenchSmoke::VulkanWorkbenchSmoke(VulkanRenderContext& context, const AssetManager& viewerAssets, ViewerWorkbenchSmoke mode)
    : context_(context),
      folder_(std::filesystem::u8path(viewerAssets.resolvePath("logs/vulkan-ui-smoke")) / newPersistentId()),
      project_(folder_ / "cold-mip.renderproj"), image_(folder_ / "cold-mip.ppm"),
      captureFolder_(folder_.parent_path() / (mode == ViewerWorkbenchSmoke::SrgbWindowColor ? "capture-srgb" : "capture-default")),
      mode_(mode) {
    if (captureRequested()) {
        context_.enableWindowReadback(mode_ == ViewerWorkbenchSmoke::SrgbWindowColor
            ? VulkanWindowColorPreference::Srgb : VulkanWindowColorPreference::Default);
    }
    std::filesystem::create_directories(folder_);
    // 4×4 纯绿纹理应产生三层 mip，并使场景中大面积木地板变绿。
    std::ofstream output(image_, std::ios::binary);
    output << "P6\n4 4\n255\n";
    for (unsigned pixel = 0; pixel < 16; ++pixel) output.write("\x10\xff\x20", 3);
    output.close();
    if (!output) throw std::runtime_error("Could not write the workbench cold mip fixture.");

    AssetManager fixtureAssets(context_, viewerAssets.getRootPath());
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

void VulkanWorkbenchSmoke::checkCaptureAvailability() {
    if (!captureRequested() || checkedCapture_) return;
    checkedCapture_ = true;
    const auto attachment = context_.windowAttachment();
    if (!attachment.readbackSupported) {
        Logger::Warn("Vulkan window color diagnostic unavailable. Surface does not support transfer readback.");
        return;
    }
    if (mode_ == ViewerWorkbenchSmoke::SrgbWindowColor &&
        attachment.format != VK_FORMAT_B8G8R8A8_SRGB && attachment.format != VK_FORMAT_R8G8B8A8_SRGB) {
        Logger::Warn("Vulkan window color diagnostic unavailable. Surface does not support an sRGB window attachment.");
        return;
    }
    std::filesystem::create_directories(captureFolder_);
    captureAvailable_ = true;
}

void VulkanWorkbenchSmoke::afterEditorDraw(unsigned frame) {
    if (captureAvailable_ && capturesWindow(frame)) {
        const auto screen = ImGui::GetIO().DisplaySize;
        const ImVec2 marker(screen.x - 36.f, 24.f);
        // 不透明色块避开控制面板和字体，用于独立核对两种窗口附件的编码。
        ImGui::GetForegroundDrawList()->AddRectFilled({marker.x - 12.f, marker.y - 12.f},
            {marker.x + 12.f, marker.y + 12.f}, IM_COL32(markerRgb[0], markerRgb[1], markerRgb[2], 255));
        markerUv_ = {marker.x / screen.x, marker.y / screen.y};
    }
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

void VulkanWorkbenchSmoke::recordWindowPixels(unsigned frame) {
    if (captureAvailable_ && capturesWindow(frame) && !context_.recordWindowReadback())
        throw std::runtime_error("Vulkan workbench smoke could not record a window readback.");
}

void VulkanWorkbenchSmoke::verifyWindowPixels(unsigned frame, bool cleared) const {
    const auto pixels = context_.takeWindowReadback();
    if (!pixels) throw std::runtime_error("Vulkan workbench had no presented window pixels.");
    const auto x = static_cast<std::uint32_t>(markerUv_.x * pixels->width);
    const auto y = static_cast<std::uint32_t>(markerUv_.y * pixels->height);
    const auto offset = (std::size_t(y) * pixels->width + x) * 3;
    std::array<int, 3> read{};
    for (std::size_t channel = 0; channel < read.size(); ++channel) read[channel] = pixels->rgb.at(offset + channel);

    const auto path = captureFolder_ / ("frame-" + std::to_string(frame) + ".ppm");
    std::ofstream output(path, std::ios::binary);
    output << "P6\n" << pixels->width << " " << pixels->height << "\n255\n";
    output.write(reinterpret_cast<const char*>(pixels->rgb.data()), static_cast<std::streamsize>(pixels->rgb.size()));
    output.close();
    if (!output) throw std::runtime_error("Could not write the actual Vulkan window pixels.");
    Logger::Info("Vulkan window readback. frame=" + std::to_string(frame) + ", format=" + std::to_string(pixels->attachmentFormat) +
        ", swatch RGB=" + std::to_string(read[0]) + "," + std::to_string(read[1]) + "," + std::to_string(read[2]) +
        ", file=" + path.u8string());
    for (std::size_t channel = 0; channel < read.size(); ++channel) {
        if (std::abs(read[channel] - markerRgb[channel]) > 1)
            throw std::runtime_error("Vulkan workbench swatch used the wrong display encoding.");
        // 右下角属于状态栏。检查未被控件覆盖的场景中点。
        const auto centre = (std::size_t(pixels->height / 2) * pixels->width + pixels->width / 2) * 3;
        if (cleared && pixels->rgb.at(centre + channel) != 0)
            throw std::runtime_error("Vulkan fallback did not clear the scene outside the UI.");
    }
}

std::size_t VulkanWorkbenchSmoke::greenPixels(const RenderedFrame& frame) const {
    if (!frame.displayColor) throw std::runtime_error("Vulkan workbench smoke lost its display texture.");
    const auto pixels = context_.readColorPixels(*frame.displayColor);
    return std::count_if(pixels.begin(), pixels.end(), [](glm::vec4 color) {
        return color.g > color.r + .1f && color.g > color.b + .1f;
    });
}

void VulkanWorkbenchSmoke::verifyOpenedProject(ViewerSession& session, const AssetManager& assets) const {
    const auto* floor = session.floorTarget() ? session.floorTarget()->resolve(session.scene()) : nullptr;
    if (!floor) throw std::runtime_error("Vulkan workbench smoke lost its floor target.");
    const auto texture = floor->resolvedMaterial().diffuseMap;
    const auto source = assets.textureSource(texture);
    Logger::Info("Vulkan cold mip open. status=" + session.document().status() +
        ", texture=" + (source ? source->path : "<none>") +
        ", mip count=" + std::to_string(texture ? textureMipCount(texture->desc()) : 0));
    if (session.document().status() != "Project opened" || session.document().hasUnsavedChanges() ||
        !source || !std::filesystem::equivalent(std::filesystem::u8path(source->path), image_) ||
        textureMipCount(texture->desc()) != 3)
        throw std::runtime_error("Vulkan workbench did not open and bind the cold mip override.");
}

bool VulkanWorkbenchSmoke::afterPresent(unsigned frame, bool cleared, bool uiDrawn, const RenderFrameOptions& options,
    const RenderedFrame& rendered, ViewerSession& session, const AssetManager& assets) {
    Logger::Info("Vulkan workbench smoke. frame=" + std::to_string(frame) + ", cleared=" +
        std::to_string(cleared) + ", ui=" + std::to_string(uiDrawn) + ", light markers=" +
        std::to_string(options.debugLightMarkers));
    if (!uiDrawn || cleared != (frame == 1) || options.debugLightMarkers != (frame > 0))
        throw std::runtime_error("Vulkan workbench smoke did not preserve UI input during display fallback.");
    if (captureAvailable_) {
        if (frame == 4) verifyWindowPixels(3, false);
        else if (capturesWindow(frame) && frame != 3) verifyWindowPixels(frame, cleared);
    }
    if (frame == 2) originalGreenPixels_ = greenPixels(rendered);
    if (frame != 5) return false;

    verifyOpenedProject(session, assets);
    const auto changed = greenPixels(rendered);
    Logger::Info("Vulkan cold mip project green scene pixels. before=" + std::to_string(originalGreenPixels_) +
        ", after=" + std::to_string(changed));
    if (changed < originalGreenPixels_ + 1000)
        throw std::runtime_error("The workbench scene did not draw the opened texture override.");
    return true;
}

}
