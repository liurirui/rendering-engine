#pragma once

#include <Base/Bounds.h>
#include <Base/Constants.h>
#include <glm/glm.hpp>

NAMESPACE_START

struct CameraView;
struct RenderFrameInput;
class RenderQueue;
class RenderContext;

class Frustum {
public:
    explicit Frustum(const glm::mat4& viewProjection);
    bool intersects(const Bounds& bounds) const;

private:
    glm::vec4 planes_[6]{};
};

// 降水遮挡与阴影共用投影体，另为风动几何保留静止姿态。
enum class CasterMode { None, Shadows, Shelter };

class RenderQueueBuilder {
public:
    void build(const RenderFrameInput& input, const CameraView& view, RenderQueue& output, RenderContext* context = nullptr,
        CasterMode casters = CasterMode::Shadows) const;
};

NAMESPACE_END
