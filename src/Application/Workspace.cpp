#include "Workspace.h"
#include <algorithm>
#include <cmath>

namespace realtimerenderingengine {

bool WorkspaceRect::contains(glm::vec2 position) const {
    const auto local = position - glm::vec2(origin);
    return local.x >= 0 && local.y >= 0 && local.x < size.x && local.y < size.y;
}

WorkspaceLayout WorkspaceLayout::arrange(const ViewerWindowStatus& window, bool workbench) {
    WorkspaceLayout result;
    result.logical = window.logicalSize;
    result.framebuffer = window.framebufferSize;
    const auto w = result.logical.x;
    const auto h = result.logical.y;
    if (w <= 0 || h <= 0 || result.framebuffer.x <= 0 || result.framebuffer.y <= 0) return result;
    if (!workbench || h <= 120) {
        result.setImage({{0, 0}, {w, h}});
        return result;
    }

    const bool narrow = w <= 1050;
    const int left = narrow ? 0 : (w <= 1320 ? 212 : 240);
    const int right = narrow ? 0 : (w <= 1320 ? 280 : 320);
    const int bottom = narrow || h < 440 ? 0 : (h <= 780 ? 136 : 170);
    const int height = h - 76 - bottom - 26;
    result.header = {{0, 0}, {w, 40}};
    result.toolbar = {{0, 40}, {w, 36}};
    result.left = {{0, 76}, {left, height}};
    result.right = {{w - right, 76}, {right, height}};
    result.bottom = {{0, 76 + height}, {w, bottom}};
    result.status = {{0, h - 26}, {w, 26}};
    result.setImage({{left, 76}, {w - left - right, height}});
    return result;
}

void WorkspaceLayout::setImage(WorkspaceRect rect) {
    image = {};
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
    image = rect;
    pixels = {start, extent};
}

std::optional<glm::ivec2> WorkspaceLayout::pixelAt(glm::vec2 position) const {
    if (!image.contains(position)) return {};
    const auto uv = (glm::dvec2(position) - glm::dvec2(image.origin)) / glm::dvec2(image.size);
    return glm::ivec2(uv * glm::dvec2(pixels.size));
}

bool WorkspaceLayout::sameImage(const WorkspaceLayout& other) const {
    return pixels.size.x > 0 && pixels.size.y > 0 && logical == other.logical && framebuffer == other.framebuffer &&
        image == other.image && pixels == other.pixels;
}

bool PresentedViewport::matches(const WorkspaceLayout& next, std::uint64_t sceneId, RenderViewId viewId,
    std::uint64_t cameraId, std::uint64_t currentMeshRevision) const {
    return content == EditorDisplayContent::Scene && !remapped && scene == sceneId && view == viewId &&
        camera.cameraId == cameraId && meshRevision == currentMeshRevision && layout.sameImage(next);
}

}
