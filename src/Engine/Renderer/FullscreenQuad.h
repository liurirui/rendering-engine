#pragma once

#include <RHI/RenderContext.h>

NAMESPACE_START

inline std::unique_ptr<Geometry> createFullscreenQuad(RenderContext& context) {
    static const float vertices[] = {
        -1.0f,  1.0f, 0.0f, 1.0f,
        -1.0f, -1.0f, 0.0f, 0.0f,
         1.0f, -1.0f, 1.0f, 0.0f,
        -1.0f,  1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 1.0f, 0.0f,
         1.0f,  1.0f, 1.0f, 1.0f
    };
    GeometryDesc desc;
    desc.vertexCount = 6;
    desc.layout.strideBytes = 4 * sizeof(float);
    desc.layout.attributes = {{0, 2, 0}, {1, 2, 2 * sizeof(float)}};
    return context.createGeometry(desc, vertices);
}

NAMESPACE_END
