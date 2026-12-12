#pragma once

#include <Base/Constants.h>
#include <cstddef>
#include <cstdint>
#include <vector>

NAMESPACE_START

enum class IndexType { UInt16, UInt32 };
enum class PrimitiveTopology { Triangles, Lines };

// UInt16 保留无符号整数，UNorm8 在顶点读取时按 255 归一到 [0, 1]。
// 紧凑格式用于四分量关节和权重。Float32 仍允许一至四个分量。
enum class VertexFormat { Float32, UInt16, UNorm8 };

struct VertexAttribute {
    std::uint32_t location;
    std::uint32_t components;
    std::size_t offsetBytes;
    VertexFormat format = VertexFormat::Float32;
};

struct VertexLayout {
    std::size_t strideBytes = 0;
    std::vector<VertexAttribute> attributes;
};

// 校验位置唯一性、自然对齐和每条记录内的可读范围。设备上限由后端另行检查。
bool validVertexLayout(const VertexLayout& layout);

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
