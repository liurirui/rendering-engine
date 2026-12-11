#include "ShaderLayout.h"

#include <algorithm>
#include <tuple>

NAMESPACE_START

ShaderParameterScope shaderParameterScope(std::string_view blockName) {
    if (blockName == "View") return ShaderParameterScope::View;
    if (blockName == "Material") return ShaderParameterScope::Material;
    if (blockName == "Draw") return ShaderParameterScope::Draw;
    return ShaderParameterScope::Legacy;
}

namespace {

class LayoutSignature {
public:
    void integer(std::uint64_t value) {
        for (unsigned shift = 0; shift < 64; shift += 8)
            byte(static_cast<std::uint8_t>(value >> shift));
    }
    void text(std::string_view value) {
        integer(value.size());
        for (unsigned char character : value) byte(character);
    }
    void type(const ShaderValueLayout& value) {
        integer(static_cast<std::uint8_t>(value.scalar));
        integer(value.components);
        integer(value.columns);
    }
    std::uint64_t value() const { return value_; }

private:
    void byte(std::uint8_t value) {
        value_ = (value_ ^ value) * 1099511628211ull;
    }
    std::uint64_t value_ = 14695981039346656037ull;
};

} // 匿名命名空间结束

void finalizeShaderProgramLayout(ShaderProgramLayout& layout) {
    // 各后端返回反射资源的迭代顺序不同，固定顺序便于调试和比较热重载前后的接口。
    std::sort(layout.blocks.begin(), layout.blocks.end(), [](const auto& a, const auto& b) {
        return std::tie(a.name, a.stages, a.binding) < std::tie(b.name, b.stages, b.binding);
    });
    std::sort(layout.samplers.begin(), layout.samplers.end(), [](const auto& a, const auto& b) {
        return std::tie(a.name, a.stages, a.bindings) < std::tie(b.name, b.stages, b.bindings);
    });
    std::sort(layout.vertexInputs.begin(), layout.vertexInputs.end(), [](const auto& a, const auto& b) {
        return std::tie(a.location, a.name) < std::tie(b.location, b.name);
    });
    LayoutSignature hash;
    hash.integer(layout.stages);
    hash.integer(layout.blocks.size());
    for (auto& block : layout.blocks) {
        std::sort(block.members.begin(), block.members.end(), [](const auto& a, const auto& b) {
            return std::tie(a.offset, a.name) < std::tie(b.offset, b.name);
        });
        hash.text(block.name);
        hash.integer(static_cast<std::uint8_t>(block.scope));
        hash.integer(block.stages);
        hash.integer(block.binding);
        hash.integer(block.byteSize);
        hash.integer(block.members.size());
        for (const auto& member : block.members) {
            hash.text(member.name);
            hash.type(member.type);
            hash.integer(member.offset);
            hash.integer(member.arrayCount);
            hash.integer(member.arrayStride);
            hash.integer(member.matrixStride);
            hash.integer(member.rowMajor);
        }
    }
    hash.integer(layout.samplers.size());
    for (const auto& sampler : layout.samplers) {
        hash.text(sampler.name);
        hash.integer(static_cast<std::uint32_t>(sampler.kind));
        hash.integer(sampler.stages);
        hash.integer(sampler.bindings.size());
        for (auto binding : sampler.bindings) hash.integer(static_cast<std::uint32_t>(binding));
    }
    hash.integer(layout.vertexInputs.size());
    for (const auto& input : layout.vertexInputs) {
        hash.text(input.name);
        hash.integer(input.location);
        hash.type(input.type);
        hash.integer(input.arrayDimensions.size());
        for (auto dimension : input.arrayDimensions) hash.integer(dimension);
        hash.integer(input.locationCount);
    }
    layout.signature = hash.value();
}

NAMESPACE_END
