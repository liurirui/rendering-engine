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

class RenderQueueBuilder {
public:
    void build(const RenderFrameInput& input, const CameraView& view, RenderQueue& output, RenderContext* context = nullptr,
        bool prepareShelter = false) const;
};

NAMESPACE_END
