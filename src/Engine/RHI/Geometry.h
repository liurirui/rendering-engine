#pragma once

#include <Base/Constants.h>
#include <cstddef>
#include <cstdint>
#include <vector>

NAMESPACE_START

enum class IndexType { UInt16, UInt32 };
enum class PrimitiveTopology { Triangles, Lines };

struct VertexAttribute {
    std::uint32_t location;
    std::uint32_t components;
    std::size_t offsetBytes;
};

struct VertexLayout {
    std::size_t strideBytes = 0;
    std::vector<VertexAttribute> attributes;
};

struct GeometryDesc {
    VertexLayout layout;
    std::uint32_t vertexCount = 0;
    std::uint32_t indexCount = 0;
    IndexType indexType = IndexType::UInt32;
};

// 非索引间接绘制命令，对应 OpenGL 与 Vulkan 的四个 32 位字段，firstInstance 须为零。
struct DrawIndirectCommand {
    std::uint32_t vertexCount = 0;
    std::uint32_t instanceCount = 0;
    std::uint32_t firstVertex = 0;
    std::uint32_t firstInstance = 0;
};

inline std::size_t indexSize(IndexType type) {
    return type == IndexType::UInt16 ? sizeof(std::uint16_t) : sizeof(std::uint32_t);
}

class Geometry {
public:
    virtual ~Geometry() = default;
};

NAMESPACE_END
