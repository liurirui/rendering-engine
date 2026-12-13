#pragma once

#include "ViewerPresentation.h"
#include <Base/Camera.h>
#include <Renderer/RenderFrameOptions.h>

namespace realtimerenderingengine {

// 坐标均从客户区左上角起算，左闭右开。图像边界之外（含留黑）不属于场景。
struct WorkspaceRect {
    glm::ivec2 origin{0};
    glm::ivec2 size{0};
    bool contains(glm::vec2 position) const;
    bool operator==(const WorkspaceRect& other) const {
        return origin == other.origin && size == other.size;
    }
};

struct WorkspaceLayout {
    glm::ivec2 logical{0};
    glm::ivec2 framebuffer{0};
    WorkspaceRect image;
    WorkspaceRect pixels;
    WorkspaceRect left, right, bottom, header, toolbar, status;

    static WorkspaceLayout arrange(const ViewerWindowStatus& window, bool workbench);
    // 两条边分别取整，防止分数缩放时相邻区域重叠或出现缝隙。
    void setImage(WorkspaceRect rect);
    std::optional<glm::ivec2> pixelAt(glm::vec2 position) const;
    bool sameImage(const WorkspaceLayout& other) const;
};

enum class EditorDisplayContent { Scene, TemporalDiagnostic, FroxelSlice, None };

// 只保存实际成功呈现的映射与未抖动相机，不持有上一帧纹理或场景引用。
struct PresentedViewport {
    WorkspaceLayout layout;
    std::uint64_t scene = 0;
    RenderViewId view;
    CameraView camera;
    EditorDisplayContent content = EditorDisplayContent::None;
    bool remapped = false;
    std::uint64_t meshRevision = 0;

    bool matches(const WorkspaceLayout& next, std::uint64_t sceneId, RenderViewId viewId,
        std::uint64_t cameraId, std::uint64_t currentMeshRevision) const;
};

}
