#pragma once

#include <Base/Constants.h>
#include <RHI/Texture2D.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

NAMESPACE_START

enum class GraphicsShaderStage : std::uint8_t {
    Vertex = 1, Fragment = 2, Geometry = 4
};

using GraphicsShaderStages = std::uint8_t;

constexpr GraphicsShaderStages shaderStageMask(GraphicsShaderStage stage) {
    return static_cast<GraphicsShaderStages>(stage);
}

enum class ShaderParameterScope : std::uint8_t { Legacy, View, Material, Draw };
enum class ShaderScalarType : std::uint8_t { Unknown, Float, Double, Int, UInt, Bool };

struct ShaderValueLayout {
    ShaderScalarType scalar = ShaderScalarType::Unknown;
    std::uint32_t components = 1;
    std::uint32_t columns = 1;
};

struct ShaderMemberLayout {
    std::string name;
    ShaderValueLayout type;
    std::size_t offset = 0;
    std::uint32_t arrayCount = 1;
    std::size_t arrayStride = 0;
    std::size_t matrixStride = 0;
    bool rowMajor = false;
};

struct ShaderBlockLayout {
    std::string name;
    ShaderParameterScope scope = ShaderParameterScope::Legacy;
    GraphicsShaderStages stages = 0;
    std::uint32_t binding = 0;
    std::size_t byteSize = 0;
    std::vector<ShaderMemberLayout> members;
    GraphicsShaderStages activeStages = 0; // 按链接或 SPIR-V 实际访问反射得到的阶段。
    bool namedParameters = false; // Shader 的具名设置接口会写入该块。
};

struct ShaderSamplerLayout {
    std::string name;
    TextureKind kind = TextureKind::TwoD;
    // OpenGL 4.2 不提供单个采样器的阶段信息，此时 stages 为零。
    GraphicsShaderStages stages = 0;
    // 初次链接时各元素的纹理单元或描述符槽，未激活的数组元素用 -1 表示。
    std::vector<std::int32_t> bindings;
};

struct ShaderUniformLayout {
    std::string name;
    ShaderValueLayout type;
    std::uint32_t arrayCount = 1;
};

struct ShaderVertexInputLayout {
    std::string name;
    std::uint32_t location = 0;
    ShaderValueLayout type;
    std::vector<std::uint32_t> arrayDimensions;
    std::uint32_t locationCount = 1;
};

struct ShaderFragmentStorageLayout {
    std::string name;
    std::uint32_t binding = 0;
    std::size_t minimumByteSize = 0;
};

struct ShaderProgramLayout {
    GraphicsShaderStages stages = 0;
    std::vector<ShaderBlockLayout> blocks;
    std::vector<ShaderSamplerLayout> samplers;
    std::vector<ShaderVertexInputLayout> vertexInputs;
    // 反射布局和绑定在同一后端内相同时签名相同，不包含程序对象地址或源码摘要。
    std::uint64_t signature = 0;
    std::vector<ShaderFragmentStorageLayout> fragmentStorageBuffers;
    // OpenGL 的独立 uniform。Vulkan 转写后的变量归入对应的 blocks。
    std::vector<ShaderUniformLayout> standaloneUniforms;
};

struct VertexLayout;
// 反射阶段拒绝任何顶点布局都无法提供的输入，避免热替换后才发现不可绘制。
bool supportedVertexInput(const ShaderValueLayout& type);
// 供已通过格式校验的几何使用。浮点属性缺省时仍可用默认值，整数属性必须显式提供。
bool compatibleVertexInputs(const ShaderProgramLayout& program, const VertexLayout& layout);

ShaderParameterScope shaderParameterScope(std::string_view blockName);
void finalizeShaderProgramLayout(ShaderProgramLayout& layout);
// 按 Vulkan 的每阶段资源总量核对布局，片元阶段包含绘制目标的颜色附件。
bool validVulkanStageResources(const ShaderProgramLayout& layout, GraphicsShaderStage stage,
    std::uint32_t limit, std::size_t colorAttachmentCount = 0);

NAMESPACE_END
