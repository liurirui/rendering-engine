#pragma once

#include <Renderer/RenderFrameOptions.h>
#include <Renderer/RenderGraph/RenderGraphPass.h>
#include <glm/mat4x4.hpp>

NAMESPACE_START

class Shader;
class RenderContext;

// 同一帧的前向、表面属性、反射与降水粒子都读取这一份俯视深度。
struct Precipitation {
    SurfaceWeather surface;
    glm::mat4 clipFromWorld{1.f};
    RenderGraphResourceHandle depth;
    bool cached = false;
    float time = 0.f;

    void declareRead(std::vector<RenderGraphResourceAccess>& accesses) const;
    void bind(RenderContext& context, Shader& shader, const RenderGraphPassInputs& inputs, bool particles = false) const;
};

NAMESPACE_END
